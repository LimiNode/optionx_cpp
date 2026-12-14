#include <gtest/gtest.h>
#include <optionx_cpp/trading_system.hpp>
#include "support/trading_system/SyntheticHost.hpp"
#include <chrono>
#include <filesystem>

namespace {
namespace ts = optionx::trading_system;
namespace support = optionx::test_support;
using Kind = ts::StorageResultKind;
using State = ts::ExecutionOperationState;

struct Database {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("optionx_7eb_" + std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + ".mdbx");
    mdbxc::Config config() const { mdbxc::Config c; c.pathname = path.string(); c.no_subdir = true; return c; }
    ~Database() { std::error_code e; std::filesystem::remove(path, e); }
};
ts::ExecutionOperationRecord op(std::uint64_t id = 1, std::uint64_t account = 11, std::uint64_t scope = 1000) {
    return {"op-" + std::to_string(id), "client-" + std::to_string(id), id, id, id, account, scope,
            State::PREPARED, 0, {}, 1};
}
ts::StorageResult append(ts::TradingSystemStorage::UnitOfWork& u, const ts::ExecutionOperationRecord& value) {
    const auto id = u.next_journal_event_id_for_append();
    if (id.kind != Kind::APPLIED) return {id.kind, id.message};
    return u.append_journal({id.value, "EXECUTION_OPERATION", "operation:" + value.operation_id,
        value.state_revision, ts::trading_storage_schema_version,
        ts::ExecutionRecoveryManager::operation_key(value), 1, value});
}
void write(ts::TradingSystemStorage& s, const ts::ExecutionOperationRecord& value) {
    auto u = s.begin();
    ASSERT_TRUE(append(u, value).succeeded());
    ASSERT_TRUE(u.commit().succeeded());
}
void migrate(ts::TradingSystemStorage& s, std::uint64_t generation = 0) {
    auto u = s.begin();
    const auto result = u.rebuild_recovery_index(generation);
    ASSERT_TRUE(result.succeeded()) << result.message;
    ASSERT_TRUE(u.commit().succeeded());
}
ts::RecoveryDiscoveryQuery query(ts::RecoveryDiscoveryKind kind = ts::RecoveryDiscoveryKind::OUTSTANDING_OPERATIONS) {
    ts::RecoveryDiscoveryQuery q; q.account_id = 11; q.risk_scope_id = 1000; q.kind = kind; return q;
}
void alter(ts::TradingSystemStorage& s, const std::string& key, const std::optional<std::string>& value) {
    mdbxc::KeyValueTable<std::string, std::string> rows(s.connection(), "ts_recovery_index");
    auto txn = s.connection()->transaction(mdbxc::TransactionMode::WRITABLE);
    if (value) rows.insert_or_assign(key, *value, txn); else rows.erase(key, txn);
    txn.commit();
}

TEST(TradingSystemBatch7EB, LegacyStorageNeedsExplicitAtomicMigration) {
    Database db;
    { ts::TradingSystemStorage s(db.config()); write(s, op());
      EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
      { auto u = s.begin(); ASSERT_TRUE(u.rebuild_recovery_index().succeeded()); }
      EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
      migrate(s);
      ASSERT_EQ(s.recovery_discovery(query()).entries.size(), 1U); }
    ts::TradingSystemStorage reopened(db.config());
    EXPECT_EQ(reopened.recovery_discovery(query()).entries.size(), 1U);
    EXPECT_TRUE(ts::ExecutionRecoveryManager::recover(reopened).succeeded());
}

TEST(TradingSystemBatch7EB, AbortedCanonicalAppendRollsBackHeadAndOutstandingTogether) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
    { auto u = s.begin(); ASSERT_TRUE(append(u, op()).succeeded()); }
    EXPECT_TRUE(s.recovery_discovery(query()).entries.empty());
    EXPECT_TRUE(ts::ExecutionRecoveryManager::recover(s).operations.empty());
    write(s, op());
    EXPECT_EQ(s.recovery_discovery(query()).entries.size(), 1U);
    EXPECT_TRUE(s.audit_recovery_index().succeeded());
}

TEST(TradingSystemBatch7EB, RebuildAndAppendPublishOnlyTogetherAndRejectTheOldGenerationCursor) {
    Database db;
    {
        ts::TradingSystemStorage s(db.config()); migrate(s); write(s,op()); write(s,op(2));
        auto q = query(); q.max_items = 1;
        const auto first = s.recovery_discovery(q); ASSERT_TRUE(first.next);
        { auto u = s.begin(); ASSERT_TRUE(u.rebuild_recovery_index(1).succeeded());
          ASSERT_TRUE(append(u,op(3)).succeeded()); }
        q.cursor = first.next;
        EXPECT_TRUE(s.recovery_discovery(q).succeeded());
        EXPECT_EQ(ts::ExecutionRecoveryManager::recover(s).operations.size(),2U);
        { auto u = s.begin(); ASSERT_TRUE(u.rebuild_recovery_index(1).succeeded());
          ASSERT_TRUE(append(u,op(3)).succeeded()); ASSERT_TRUE(u.commit().succeeded()); }
        EXPECT_FALSE(s.recovery_discovery(q).succeeded());
        EXPECT_TRUE(s.audit_recovery_index().succeeded());
    }
    ts::TradingSystemStorage reopened(db.config());
    const auto page = reopened.recovery_discovery(query());
    ASSERT_TRUE(page.succeeded()) << page.message;
    EXPECT_EQ(page.entries.size(),3U);
}

TEST(TradingSystemBatch7EB, IndexedAndCanonicalDiscoveryAgreeAcrossAccountsAndScopes) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
    write(s, op(1)); write(s, op(2, 12)); write(s, op(3, 11, 2000));
    const auto canonical = ts::ExecutionRecoveryManager::recover(s);
    ASSERT_TRUE(canonical.succeeded());
    for (const auto& owner : {std::make_pair(11U,1000U),std::make_pair(12U,1000U),std::make_pair(11U,2000U)}) {
        auto q = query(); q.account_id = owner.first; q.risk_scope_id = owner.second;
        const auto page = s.recovery_discovery(q); ASSERT_TRUE(page.succeeded()) << page.message;
        ASSERT_EQ(page.entries.size(), 1U);
        const auto& indexed = *page.entries[0].operation;
        EXPECT_EQ(nlohmann::json(indexed), nlohmann::json(canonical.operations.at(indexed.operation_id)));
    }
}

TEST(TradingSystemBatch7EB, PagesAreBoundedAndCursorsAreInvalidatedByCanonicalWrites) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
    for (std::uint64_t id = 1; id <= 5; ++id) write(s, op(id));
    auto q = query(); q.max_items = 2;
    auto first = s.recovery_discovery(q); ASSERT_TRUE(first.succeeded()) << first.message;
    ASSERT_EQ(first.entries.size(), 2U); ASSERT_TRUE(first.next);
    EXPECT_LE(first.index_visits, 3U); EXPECT_EQ(first.canonical_reads, 2U);
    q.cursor = first.next;
    auto second = s.recovery_discovery(q); ASSERT_TRUE(second.succeeded()); ASSERT_EQ(second.entries.size(), 2U);
    q.cursor = second.next;
    auto last = s.recovery_discovery(q); ASSERT_TRUE(last.succeeded()); EXPECT_EQ(last.entries.size(), 1U); EXPECT_FALSE(last.next);
    q.cursor = first.next; q.account_id = 12; EXPECT_FALSE(s.recovery_discovery(q).succeeded());
    q.account_id = 11; write(s, op(6)); EXPECT_FALSE(s.recovery_discovery(q).succeeded());
    q.cursor.reset(); q.max_items = 65; EXPECT_FALSE(s.recovery_discovery(q).succeeded());
    q.max_items = 2; q.max_bytes = 1; EXPECT_FALSE(s.recovery_discovery(q).succeeded());
}

TEST(TradingSystemBatch7EB, MissingAndForeignEntriesFailClosedWithoutChangingCanonicalRecovery) {
    for (bool foreign : {false,true}) {
        Database db; ts::TradingSystemStorage s(db.config()); migrate(s); write(s, op()); write(s, op(2, 12));
        mdbxc::KeyValueTable<std::string,std::string> rows(s.connection(), "ts_recovery_index");
        const auto first_key = "o|00000000000000001000|00000000000000000011|op-1";
        if (foreign) alter(s, first_key, rows.find("h|op-2")); else alter(s, first_key, {});
        EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
        EXPECT_FALSE(s.audit_recovery_index().succeeded());
        EXPECT_EQ(ts::ExecutionRecoveryManager::recover(s).operations.size(), 2U);
    }
}

TEST(TradingSystemBatch7EB, StaleHeadAndMissingManifestAreRejectedAfterRestart) {
    for (bool missing_manifest : {false,true}) {
        Database db;
        { ts::TradingSystemStorage s(db.config()); migrate(s); write(s, op());
          mdbxc::KeyValueTable<std::string,std::string> rows(s.connection(), "ts_recovery_index");
          const auto old = rows.find("h|op-1");
          auto next = op(); next.state = State::SUBMISSION_STARTED; next.state_revision = 1; write(s, next);
          if (missing_manifest) alter(s, "!manifest", {}); else alter(s, "h|op-1", old); }
        ts::TradingSystemStorage s(db.config());
        EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
        EXPECT_TRUE(ts::ExecutionRecoveryManager::recover(s).succeeded());
    }
}

TEST(TradingSystemBatch7EB, UnrelatedWriteCannotResealAnAlreadyMissingIndexEntry) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s); write(s,op());
    alter(s,"o|00000000000000001000|00000000000000000011|op-1",{});
    { auto u = s.begin(); EXPECT_FALSE(append(u,op(2)).succeeded());
      EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_EQ(ts::ExecutionRecoveryManager::recover(s).operations.size(),1U);
    EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
    EXPECT_FALSE(s.audit_recovery_index().succeeded());
}

TEST(TradingSystemBatch7EB, RevisionGapPoisonsWriterAndCannotBeMigratedFromLegacy) {
    for (bool enabled : {false,true}) {
        Database db; ts::TradingSystemStorage s(db.config()); if(enabled) migrate(s); write(s, op());
        auto gap = op(); gap.state = State::SUBMISSION_STARTED; gap.state_revision = 2;
        if (enabled) {
            auto u = s.begin(); EXPECT_FALSE(append(u, gap).succeeded()); EXPECT_FALSE(u.commit().succeeded());
            EXPECT_EQ(ts::ExecutionRecoveryManager::recover(s).operations.at("op-1").state_revision, 0U);
        } else {
            write(s, gap); auto u = s.begin(); EXPECT_FALSE(u.rebuild_recovery_index().succeeded()); EXPECT_FALSE(u.commit().succeeded());
        }
    }
}

TEST(TradingSystemBatch7EB, GenerationRevisionAndUnsupportedManifestCannotBeIgnored) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
    { auto u = s.begin(); EXPECT_FALSE(u.rebuild_recovery_index(0).succeeded()); EXPECT_FALSE(u.commit().succeeded()); }
    migrate(s, 1);
    alter(s, "!manifest", std::string("{\"schema\":\"future/v2\",\"version\":2}"));
    EXPECT_FALSE(s.recovery_discovery(query()).succeeded());
    EXPECT_FALSE(s.audit_recovery_index().succeeded());
}

TEST(TradingSystemBatch7EB, WriterCannotPublishUnsupportedExtensionOrBackdatedRevisionAsTrustedHead) {
    for (bool backdated : {false,true}) {
        Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
        auto value=op();
        ts::JournalEvent first{100,"EXECUTION_OPERATION","operation:"+value.operation_id,0,1,
            ts::ExecutionRecoveryManager::operation_key(value),1,value};
        { auto u=s.begin(); ASSERT_TRUE(u.append_journal(first).succeeded()); ASSERT_TRUE(u.commit().succeeded()); }
        value.state=State::SUBMISSION_STARTED; value.state_revision=1;
        ts::JournalEvent next{backdated?1U:101U,"EXECUTION_OPERATION","operation:"+value.operation_id,1,1,
            ts::ExecutionRecoveryManager::operation_key(value),1,value};
        if(!backdated) next.payload["platform_receipt_version"]=2;
        { auto u=s.begin(); EXPECT_FALSE(u.append_journal(next).succeeded()); EXPECT_FALSE(u.commit().succeeded()); }
        const auto canonical=ts::ExecutionRecoveryManager::recover(s);
        ASSERT_TRUE(canonical.succeeded()) << canonical.diagnostic;
        EXPECT_EQ(canonical.operations.at(value.operation_id).state_revision,0U);
        EXPECT_TRUE(s.audit_recovery_index().succeeded());
    }
}

TEST(TradingSystemBatch7EB, TerminalPhysicalGroupSurvivesUntilLogicalCompletionAndRestart) {
    Database db;
    auto broker = std::make_shared<ts::SimulatedExecutionAdapter::State>();
    support::SyntheticConfig config;
    constexpr std::int64_t now = 9 * 3600 * 1000;
    config.accounts[1000] = {ts::RiskAvailability::SUPPORTED, support::usd(10000), now, 1};
    { support::SyntheticHost host(db.config(), config, now, broker); migrate(host.storage());
      ASSERT_TRUE(host.accept(support::synthetic_buy()).succeeded());
      const auto group = host.series().current_group_id;
      ASSERT_TRUE(host.submit(group).succeeded()); host.broker_result(group, 0, 80);
      ASSERT_TRUE(host.observe(group).succeeded());
      EXPECT_TRUE(host.storage().recovery_discovery(query()).entries.empty());
      EXPECT_EQ(host.storage().recovery_discovery(query(ts::RecoveryDiscoveryKind::INCOMPLETE_GROUPS)).entries.size(), 1U);
      EXPECT_EQ(host.reserved(1000), 100);
      ASSERT_TRUE(host.storage().audit_recovery_index().succeeded()); }
    { support::SyntheticHost host(db.config(), config, now, broker);
      ASSERT_EQ(host.storage().recovery_discovery(query(ts::RecoveryDiscoveryKind::INCOMPLETE_GROUPS)).entries.size(), 1U);
      ASSERT_TRUE(host.complete(host.series().current_group_id).succeeded());
      EXPECT_TRUE(host.storage().recovery_discovery(query(ts::RecoveryDiscoveryKind::INCOMPLETE_GROUPS)).entries.empty());
      EXPECT_TRUE(host.storage().audit_recovery_index().succeeded()); }
}

TEST(TradingSystemBatch7EB, PendingValuationDiscoveryPreservesNativeEvidenceAndOwner) {
    Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
    ts::SettlementRecord record{{91, 1, 1, 1, ts::OutcomeKind::WIN, ts::ExecutionEvidence::EXECUTED,
        ts::MoneyAmount{100, 2, optionx::CurrencyType::EUR}}, {100, 2, optionx::CurrencyType::EUR}, {}, false, 1};
    { auto u = s.begin();
      ASSERT_TRUE(u.put_physical_trade({1,1,1,11,1000,"SETTLED","offline",0,1}, 0).succeeded());
      ASSERT_TRUE(u.put_settlement(record).succeeded()); ASSERT_TRUE(u.commit().succeeded()); }
    auto q = query(ts::RecoveryDiscoveryKind::PENDING_VALUATIONS);
    const auto page = s.recovery_discovery(q); ASSERT_TRUE(page.succeeded()) << page.message;
    ASSERT_EQ(page.entries.size(), 1U);
    EXPECT_EQ(page.entries[0].pending_valuation->native_profit.currency, optionx::CurrencyType::EUR);
    EXPECT_EQ(page.entries[0].pending_valuation->settlement.settlement_id, s.pending_valuations().values.at(0).settlement.settlement_id);
    q.account_id = 12; EXPECT_TRUE(s.recovery_discovery(q).entries.empty());
    EXPECT_TRUE(s.audit_recovery_index().succeeded());
}

TEST(TradingSystemBatch7EB, PartialMultiAccountGroupDoesNotHideTheOtherPhysicalExposure) {
    Database db;
    auto broker = std::make_shared<ts::SimulatedExecutionAdapter::State>();
    support::SyntheticConfig config;
    config.targets = {{11,1000},{12,2000}};
    constexpr std::int64_t now = 9 * 3600 * 1000;
    for (auto scope : {1000U,2000U})
        config.accounts[scope] = {ts::RiskAvailability::SUPPORTED,support::usd(10000),now,1};
    support::SyntheticHost host(db.config(),config,now,broker); migrate(host.storage());
    ASSERT_TRUE(host.accept(support::synthetic_buy()).succeeded());
    const auto group = host.series().current_group_id;
    ASSERT_TRUE(host.submit(group).succeeded());
    host.broker_result(group,0,80);
    ASSERT_TRUE(host.observe(group).succeeded());
    EXPECT_TRUE(host.storage().recovery_discovery(query()).entries.empty());
    auto other = query(); other.account_id = 12; other.risk_scope_id = 2000;
    ASSERT_EQ(host.storage().recovery_discovery(other).entries.size(),1U);
    const auto canonical = ts::ExecutionRecoveryManager::recover(host.storage());
    const auto indexed = *host.storage().recovery_discovery(other).entries[0].operation;
    EXPECT_EQ(nlohmann::json(indexed),nlohmann::json(canonical.operations.at(indexed.operation_id)));
    EXPECT_EQ(host.reserved(1000),100); EXPECT_EQ(host.reserved(2000),100);
    EXPECT_FALSE(host.complete(group).succeeded());
    other.kind = ts::RecoveryDiscoveryKind::INCOMPLETE_GROUPS;
    EXPECT_EQ(host.storage().recovery_discovery(other).entries.size(),1U);
    EXPECT_TRUE(host.storage().audit_recovery_index().succeeded());
}

TEST(TradingSystemBatch7EB, ValuationResolutionRollsBackAndInvalidatesSettlementOnlyCursors) {
    Database db;
    {
        ts::TradingSystemStorage s(db.config());
        { auto u = s.begin(); ASSERT_TRUE(u.rebuild_admission_scope_index().succeeded());
          ASSERT_TRUE(u.commit().succeeded()); }
        migrate(s);
        for (std::uint64_t id : {91U, 92U}) {
            ts::SettlementRecord record{{id, 1, 1, id, ts::OutcomeKind::WIN, ts::ExecutionEvidence::EXECUTED,
                ts::MoneyAmount{100, 2, optionx::CurrencyType::EUR}}, {100, 2, optionx::CurrencyType::EUR}, {}, false, 1};
            auto u = s.begin();
            ASSERT_TRUE(u.put_physical_trade({id,1,1,11,1000,"SETTLED","offline",0,1}, 0).succeeded());
            ASSERT_TRUE(u.put_settlement(record).succeeded()); ASSERT_TRUE(u.commit().succeeded());
        }
        auto q = query(ts::RecoveryDiscoveryKind::PENDING_VALUATIONS); q.max_items = 1;
        const auto first = s.recovery_discovery(q); ASSERT_TRUE(first.next);
        ts::ValuationTransition resolved;
        resolved.settlement_id = 91;
        resolved.logical_currency = optionx::CurrencyType::USD;
        resolved.valuation = {optionx::CurrencyType::EUR, optionx::CurrencyType::USD,
            1, 1, 123, "offline", "fx-91", "EXACT_FIXED_POINT", true, 2};
        resolved.journal = {1303, "VALUATION_RESOLVED", "group:1", 0, 1, "valuation-91", 123,
            {{"settlement_id", 91}}};
        { auto u = s.begin(); ASSERT_TRUE(u.record_valuation_resolution_atomic(resolved).succeeded()); }
        EXPECT_EQ(s.pending_valuations().values.size(), 2U);
        q.cursor = first.next;
        EXPECT_TRUE(s.recovery_discovery(q).succeeded());
        { auto u = s.begin(); ASSERT_TRUE(u.record_valuation_resolution_atomic(resolved).succeeded());
          ASSERT_TRUE(u.commit().succeeded()); }
        EXPECT_FALSE(s.recovery_discovery(q).succeeded());
        q.cursor.reset();
        ASSERT_EQ(s.recovery_discovery(q).entries.size(), 1U);
        EXPECT_EQ(s.recovery_discovery(q).entries[0].pending_valuation->settlement.settlement_id, 92U);
        EXPECT_TRUE(s.audit_recovery_index().succeeded());
    }
    ts::TradingSystemStorage s(db.config());
    const auto page = s.recovery_discovery(query(ts::RecoveryDiscoveryKind::PENDING_VALUATIONS));
    ASSERT_TRUE(page.succeeded()) << page.message;
    EXPECT_EQ(page.entries.size(), 1U);
}

TEST(TradingSystemBatch7EB, FixedOutstandingWorkDoesNotScanTerminalOperationHistory) {
    for (std::uint64_t completed : {10U, 1000U}) {
        Database db; ts::TradingSystemStorage s(db.config()); migrate(s);
        auto u = s.begin();
        for (std::uint64_t id = 1; id <= completed; ++id) {
            auto value = op(id);
            ASSERT_TRUE(append(u, value).succeeded());
            value.state = State::SUBMISSION_STARTED; ++value.state_revision;
            ASSERT_TRUE(append(u, value).succeeded());
            value.state = State::REJECTED; ++value.state_revision;
            ASSERT_TRUE(append(u, value).succeeded());
        }
        ASSERT_TRUE(append(u, op(completed + 1)).succeeded());
        ASSERT_TRUE(u.commit().succeeded());
        const auto page = s.recovery_discovery(query());
        ASSERT_TRUE(page.succeeded()) << page.message;
        ASSERT_EQ(page.entries.size(), 1U);
        EXPECT_EQ(page.index_visits, 1U);
        EXPECT_EQ(page.canonical_reads, 1U);
        EXPECT_LE(page.payload_bytes_read, 3000U);
        EXPECT_EQ(ts::ExecutionRecoveryManager::recover(s).operations.size(), completed + 1);
        EXPECT_TRUE(s.audit_recovery_index().succeeded());
    }
}
} // namespace
int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
