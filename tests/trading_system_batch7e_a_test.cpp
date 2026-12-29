#include <gtest/gtest.h>
#include <optionx_cpp/trading_system.hpp>
#include "support/trading_system/SyntheticHost.hpp"
#include <chrono>
#include <filesystem>

namespace {
namespace ts = optionx::trading_system;
namespace n = ts::detail::notifications;
using Kind = ts::StorageResultKind;
using optionx::CurrencyType;

struct Database {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("optionx_7ea_" + std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + ".mdbx");
    mdbxc::Config config() const {
        mdbxc::Config c;
        c.pathname = path.string(); c.no_subdir = true; c.max_dbs = 24;
        return c;
    }
    ~Database() { std::error_code e; std::filesystem::remove(path, e); }
};
ts::MoneyAmount money(std::int64_t units) { return {units, 2, CurrencyType::USD}; }
ts::SettlementTransition transition(std::uint64_t offset = 0) {
    ts::SettlementTransition t;
    t.settlement = {{900 + offset, 41 + offset, 80 + offset, 700 + offset,
        ts::OutcomeKind::WIN, ts::ExecutionEvidence::EXECUTED, money(100)}, money(100), std::nullopt, true, 1};
    t.journal.event_id = 1001 + offset;
    t.journal.event_type = "SETTLEMENT_APPLIED";
    t.journal.aggregate_id = "group:" + std::to_string(80 + offset);
    t.journal.state_revision = 1;
    t.journal.idempotency_key = "settlement-" + std::to_string(900 + offset);
    t.journal.payload = ts::detail::settlement_to_json(t.settlement.settlement);
    t.physical_trade = ts::PhysicalTradeRecord{700 + offset, 41 + offset, 80 + offset,
        11 + offset, 1000 + offset, "SETTLED", "broker-" + std::to_string(700 + offset), 1, 1};
    t.logical_currency = CurrencyType::USD;
    return t;
}
void seed(ts::TradingSystemStorage& store, std::uint64_t offset = 0, bool logical = false) {
    auto u = store.begin();
    ts::ReservationRecord r;
    r.reservation_id = 500 + offset; r.risk_scope_id = 1000 + offset;
    r.execution_group = {80 + offset, 1}; r.cardinality = ts::ExecutionCardinality::EXACTLY_ONE;
    r.stake = money(50); r.potential_risk = money(50); r.intent_id = 41 + offset;
    r.account_revision = 7; r.idempotency_key = "risk-" + std::to_string(41 + offset);
    r.state = ts::RiskReservationState::RESERVED;
    ASSERT_EQ(u.put_reservation(r, 0).kind, Kind::APPLIED);
    auto p = *transition(offset).physical_trade;
    p.lifecycle_state = "ADMITTED"; p.broker_trade_id = ""; p.state_revision = 0;
    ASSERT_EQ(u.put_physical_trade(p, 0).kind, Kind::APPLIED);
    ts::ExecutionRosterRecord roster;
    roster.group_id = 80 + offset; roster.intent_id = 41 + offset; roster.expected_members = 1;
    roster.members = {{700 + offset, 11 + offset, 1000 + offset, money(50)}};
    roster.reservation_bindings = {{700 + offset, 500 + offset, 1000 + offset,
        money(50), money(50), r.idempotency_key}};
    ASSERT_EQ(u.put_roster(roster).kind, Kind::APPLIED);
    if (logical) {
        ts::SeriesCheckpoint s;
        s.series = {12, 7, 0, 0}; s.status = ts::SeriesStatus::WAITING_OUTCOME;
        s.current_intent_id = 41; s.current_group_id = 80;
        s.used_intents = {41}; s.used_intent_keys = {"intent-41"};
        ASSERT_EQ(u.put_series(s, 0).kind, Kind::APPLIED);
        ASSERT_EQ(u.put_money_management({"mm.alpha", "test-state", 1, 0, 0, {{"step", 0}}}, 0).kind, Kind::APPLIED);
    }
    ASSERT_EQ(u.commit().kind, Kind::APPLIED);
}
void enable(ts::TradingSystemStorage& s, const std::string& id = "history.v1") {
    auto u = s.begin();
    ASSERT_TRUE(u.register_history_consumer("source.test", id).succeeded());
    ASSERT_EQ(u.commit().kind, Kind::APPLIED);
}
void settle(ts::TradingSystemStorage& s, std::uint64_t offset = 0) {
    auto u = s.begin();
    const auto result = u.record_physical_settlement(transition(offset));
    ASSERT_EQ(result.kind, Kind::APPLIED) << result.message;
    const auto committed = u.commit();
    ASSERT_EQ(committed.kind, Kind::APPLIED) << committed.message;
}
void corrupt(ts::TradingSystemStorage& s, const std::string& table, const std::string& key, const std::string& bytes) {
    mdbxc::KeyValueTable<std::string, std::string> rows(s.connection(), table);
    auto txn = s.connection()->transaction(mdbxc::TransactionMode::WRITABLE);
    rows.insert_or_assign((table == "ts_outbox" || table == "ts_outbox_acks")
        ? n::storage_key(key) : key, bytes, txn); txn.commit();
}
void refresh_payload(nlohmann::json& document) {
    const auto payload = document.at("payload").dump();
    document["payload_bytes"] = payload.size();
    document["payload_digest"] = n::digest(payload);
}
ts::ProjectionReceipt receipt(const ts::DurableNotification& e) {
    return {e.source_namespace, e.consumer_id, e.notification_id, e.bytes,
        "receipt-" + std::to_string(e.sequence), 1};
}

// Independent target environment: projection and receipt commit together.
// No in-memory dedup set, no unconditional upsert, and no TradeRecordDB mutation.
class HistoryTarget {
    std::shared_ptr<mdbxc::Connection> connection;
    mdbxc::KeyValueTable<std::string, std::string> records;
    mdbxc::KeyValueTable<std::string, std::string> receipts;
public:
    explicit HistoryTarget(const Database& db) : connection(mdbxc::Connection::create(db.config())),
        records(connection, "projection"), receipts(connection, "receipts") {}
    ~HistoryTarget() { connection->shutdown(); }
    ts::StorageReadResult<ts::ProjectionReceipt> apply(const std::string& bytes, bool commit = true) {
        try {
            const auto e = n::parse(bytes);
            if (e.source_namespace != "source.test" || e.consumer_id != "history.v1")
                return {Kind::CONFLICT, {}, "foreign target dataset"};
            auto txn = connection->transaction(mdbxc::TransactionMode::WRITABLE);
            const auto old = receipts.find(e.notification_id, txn);
            if (old) {
                if (*old != bytes) return {Kind::CONFLICT, {}, "target receipt collision"};
                return {Kind::DUPLICATE, receipt(e), {}};
            }
            const auto& d = e.document;
            const auto key = d.at("canonical_event_type").get<std::string>() + ":" +
                d.at("canonical_event_key").get<std::string>();
            const auto previous = records.find(key, txn);
            if (previous && n::parse(*previous).document.at("aggregate_revision") >= d.at("aggregate_revision"))
                return {Kind::CONFLICT, {}, "stale/conflicting projection revision"};
            records.insert_or_assign(key, bytes, txn);
            receipts.insert(e.notification_id, bytes, txn);
            if (!commit) return {Kind::STORAGE_ERROR, {}, "injected failure before target commit"};
            txn.commit();
            return {Kind::APPLIED, receipt(e), {}};
        } catch (const n::UnsupportedSchema& e) { return {Kind::UNSUPPORTED_SCHEMA, {}, e.what()}; }
        catch (const std::exception& e) { return {Kind::STORAGE_ERROR, {}, e.what()}; }
    }
    std::size_t count() const { return receipts.count(); }
};

namespace support = optionx::test_support;
constexpr std::int64_t writer_now = 9 * 3600 * 1000;
support::SyntheticConfig writer_config() {
    support::SyntheticConfig c;
    c.accounts[1000] = {ts::RiskAvailability::SUPPORTED, money(10000), writer_now, 1};
    return c;
}
void deliver(ts::TradingSystemStorage& s, HistoryTarget& target, const ts::DurableNotification& e) {
    const auto applied = target.apply(e.bytes);
    ASSERT_TRUE(applied.found()) << applied.message;
    auto unit = s.begin();
    const auto ack = unit.acknowledge_notification(*applied.value);
    ASSERT_EQ(ack.kind, Kind::APPLIED) << ack.message;
    ASSERT_TRUE(unit.commit().succeeded());
}

TEST(TradingSystemBatch7EA, ExecutionRecoveryWriterPublishesDeliverableEmptyJournalPayload) {
    Database db, target_db;
    auto broker = std::make_shared<ts::SimulatedExecutionAdapter::State>();
    support::SyntheticHost host(db.config(), writer_config(), writer_now, broker);
    enable(host.storage());
    ASSERT_TRUE(host.accept(support::synthetic_buy()).succeeded());
    const auto group = host.series().current_group_id;
    ASSERT_TRUE(host.submit(group).succeeded());
    host.broker_result(group, 0, 80);
    ASSERT_TRUE(host.observe(group).succeeded());
    const auto events = host.storage().journal_events("EXECUTION_SETTLED");
    ASSERT_EQ(events.values.size(), 1U);
    EXPECT_TRUE(events.values[0].payload.empty());
    const auto page = host.storage().pending_notifications("history.v1");
    ASSERT_TRUE(page.succeeded()) << page.message;
    ASSERT_EQ(page.values.size(), 1U);
    EXPECT_EQ(host.storage().notification(page.values[0].notification_id).value->bytes, page.values[0].bytes);
    HistoryTarget target(target_db);
    deliver(host.storage(), target, page.values[0]);
    EXPECT_EQ(target.count(), 1U);
    EXPECT_TRUE(host.storage().pending_notifications("history.v1").values.empty());
}

TEST(TradingSystemBatch7EA, PlatformReceiptsWriterPreservesReceiptReferenceAndDeliversAfterRestart) {
    Database db, target_db;
    std::string bytes, id, journal_key;
    {
        auto broker = std::make_shared<ts::SimulatedExecutionAdapter::State>();
        support::SyntheticHost host(db.config(), writer_config(), writer_now, broker);
        enable(host.storage());
        auto signal = support::synthetic_buy(); signal.option_type = optionx::OptionType::SPRINT;
        ASSERT_TRUE(host.accept(signal).succeeded());
        auto operation = host.operations(host.series().current_group_id).front();
        { auto unit = host.storage().begin();
          ASSERT_TRUE(unit.put_account({11, "IntradeBar", "account-11", "DEMO", 11, 1000}).succeeded());
          ASSERT_TRUE(unit.commit().succeeded()); }
        ts::FakeExecutionClock clock(writer_now);
        ts::ExecutionRecoveryManager manager(clock);
        const auto binding = manager.capture_platform_binding(host.storage(), operation, CurrencyType::USD, 2);
        ASSERT_TRUE(binding.succeeded()) << binding.message;
        ASSERT_TRUE(manager.mark_submission_started(host.storage(), operation).succeeded());
        ++operation.state_revision;
        auto raw = *binding.binding->request().create_trade_result_unique();
        raw.platform_type = optionx::PlatformType::INTRADE_BAR;
        raw.option_id = 91; raw.trade_state = optionx::TradeState::WIN; raw.profit = 0.8;
        const auto applied = manager.apply_platform_receipt(host.storage(), *binding.binding, raw,
                                                           "final", operation.state_revision);
        ASSERT_TRUE(applied.succeeded()) << applied.message;
        const auto events = host.storage().journal_events("EXECUTION_SETTLED");
        ASSERT_EQ(events.values.size(), 1U);
        const auto& event = events.values[0];
        EXPECT_EQ(event.payload.at("version"), 1);
        const auto fact = host.storage().journal_by_key(event.payload.at("platform_receipt_key").get<std::string>());
        ASSERT_TRUE(fact.found()); EXPECT_EQ(fact.value->event_type, "PLATFORM_RECEIPT");
        const auto page = host.storage().pending_notifications("history.v1");
        ASSERT_TRUE(page.succeeded()) << page.message; ASSERT_EQ(page.values.size(), 1U);
        bytes = page.values[0].bytes; id = page.values[0].notification_id; journal_key = event.idempotency_key;
    }
    ts::TradingSystemStorage s(db.config());
    const auto point = s.notification(id); ASSERT_TRUE(point.found()) << point.message;
    EXPECT_EQ(point.value->bytes, bytes);
    EXPECT_EQ(s.pending_notifications("history.v1").values.at(0).bytes, bytes);
    HistoryTarget target(target_db); deliver(s, target, *point.value);
    auto journal = ts::detail::journal_to_json(*s.journal_by_key(journal_key).value);
    journal["payload"]["platform_receipt_key"] = "foreign-receipt";
    corrupt(s, "ts_journal", journal_key, journal.dump());
    EXPECT_EQ(s.notification(id).kind, Kind::STORAGE_ERROR);
    auto unit = s.begin();
    EXPECT_EQ(unit.acknowledge_notification(receipt(*point.value)).kind, Kind::STORAGE_ERROR);
    EXPECT_FALSE(unit.commit().succeeded());
}

TEST(TradingSystemBatch7EA, HistoricalUnknownPhysicalEnvelopeSurvivesTerminalRevisionAndRestart) {
    Database db, target_db;
    std::string bytes, id;
    std::uint64_t trade_id = 0;
    {
        auto broker = std::make_shared<ts::SimulatedExecutionAdapter::State>();
        support::SyntheticHost host(db.config(), writer_config(), writer_now, broker);
        enable(host.storage());
        ASSERT_TRUE(host.accept(support::synthetic_buy()).succeeded());
        const auto group = host.series().current_group_id;
        ASSERT_TRUE(host.submit(group).succeeded());
        const auto operation = host.operations(group).front(); trade_id = operation.trade_id;
        const auto physical = support::read(host.storage().physical_trade(trade_id));
        ts::TradeSettlement unknown{1, operation.intent_id, group, trade_id,
            ts::OutcomeKind::UNKNOWN, ts::ExecutionEvidence::MAY_HAVE_EXECUTED, std::nullopt};
        {
            auto unit = host.storage().begin();
            const auto event_id = unit.next_journal_event_id_for_append();
            ASSERT_EQ(event_id.kind, Kind::APPLIED);
            ts::SettlementTransition t;
            t.journal = {event_id.value, "EXECUTION_SETTLED", "trade:" + std::to_string(trade_id),
                0, ts::trading_storage_schema_version, "settlement:1", writer_now,
                ts::detail::settlement_to_json(unknown)};
            t.settlement = {unknown, money(0), std::nullopt, true};
            t.physical_trade = physical;
            t.physical_trade->lifecycle_state = "EXECUTION_UNKNOWN";
            ++t.physical_trade->state_revision;
            t.expected_physical_trade_revision = physical.state_revision;
            const auto recorded = unit.record_physical_settlement(t);
            ASSERT_TRUE(recorded.succeeded()) << recorded.message;
            ASSERT_TRUE(unit.commit().succeeded());
        }
        const auto first = host.storage().pending_notifications("history.v1");
        ASSERT_TRUE(first.succeeded()) << first.message; ASSERT_EQ(first.values.size(), 1U);
        bytes = first.values[0].bytes; id = first.values[0].notification_id;
        host.broker_result(group, 0, 80);
        ASSERT_TRUE(host.observe(group).succeeded());
        EXPECT_GT(host.storage().physical_trade(trade_id).value->state_revision, physical.state_revision + 1);
    }
    ts::TradingSystemStorage s(db.config());
    const auto point = s.notification(id); ASSERT_TRUE(point.found()) << point.message;
    EXPECT_EQ(point.value->bytes, bytes);
    const auto page = s.pending_notifications("history.v1");
    ASSERT_TRUE(page.succeeded()) << page.message; ASSERT_EQ(page.values.size(), 2U);
    EXPECT_EQ(page.values[0].bytes, bytes);
    HistoryTarget target(target_db); deliver(s, target, *point.value);
    EXPECT_EQ(target.count(), 1U);
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
    for (int variant = 0; variant != 2; ++variant) {
        auto altered = point.value->document;
        if (variant == 0) altered["payload"]["physical_trade"]["lifecycle_state"] = "SETTLED";
        else altered["payload"]["settlement"] = page.values[1].document.at("payload").at("settlement");
        refresh_payload(altered);
        corrupt(s, "ts_outbox", id, altered.dump());
        EXPECT_EQ(s.notification(id).kind, Kind::STORAGE_ERROR);
        auto unit = s.begin();
        EXPECT_EQ(unit.acknowledge_notification(receipt(*point.value)).kind, Kind::STORAGE_ERROR);
        EXPECT_FALSE(unit.commit().succeeded());
    }
}

TEST(TradingSystemBatch7EA, CanonicalCommitAndRestartDeliverTheSameImmutableEnvelope) {
    Database db;
    std::string bytes;
    {
        ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
        const auto page = s.pending_notifications("history.v1");
        ASSERT_TRUE(page.succeeded()) << page.message; ASSERT_EQ(page.values.size(), 1U);
        bytes = page.values[0].bytes;
        const auto& p = page.values[0].document.at("payload");
        EXPECT_EQ(p.at("physical_trade").at("account_id"), 11);
        EXPECT_EQ(p.at("physical_trade").at("risk_scope_id"), 1000);
        EXPECT_EQ(p.at("settlement").at("native_profit").at("units"), 100);
    }
    ts::TradingSystemStorage s(db.config());
    EXPECT_EQ(s.pending_notifications("history.v1").values.at(0).bytes, bytes);
    EXPECT_TRUE(s.settlement(900).found());
}
TEST(TradingSystemBatch7EA, PhysicalHistoricalAnchorIsRequiredVersionedAndBounded) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    const auto event = *s.journal_by_key(e.document.at("canonical_event_key").get<std::string>()).value;
    const auto key = "physical:" + std::to_string(event.event_id);
    const auto valid = nlohmann::json{{"version", 1}, {"journal", ts::detail::journal_to_json(event)},
        {"payload", e.document.at("payload")}};
    for (int variant = 0; variant != 4; ++variant) {
        auto bad = valid;
        if (variant == 0) bad = nlohmann::json::object();
        if (variant == 1) bad["version"] = 2;
        if (variant == 2) bad["journal"]["occurred_at_ms"] = 123;
        const auto bytes = variant == 3 ? std::string(2 * ts::notification_max_bytes + 1, ' ') : bad.dump();
        corrupt(s, "ts_outbox_meta", key, bytes);
        const auto kind = variant == 1 ? Kind::UNSUPPORTED_SCHEMA : Kind::STORAGE_ERROR;
        EXPECT_EQ(s.notification(e.notification_id).kind, kind);
        EXPECT_EQ(s.pending_notifications("history.v1").kind, kind);
        { auto unit = s.begin(); EXPECT_EQ(unit.acknowledge_notification(receipt(e)).kind, kind);
          EXPECT_FALSE(unit.commit().succeeded()); }
    }
    corrupt(s, "ts_outbox_meta", key, valid.dump());
    EXPECT_TRUE(s.notification(e.notification_id).found());
}
TEST(TradingSystemBatch7EA, CurrentPhysicalProjectionCannotLoseIdentityOrChangeAtTheSameRevision) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    const auto original = ts::detail::physical_trade_to_json(*s.physical_trade(700).value);
    for (int variant = 0; variant != 4; ++variant) {
        auto bad = original;
        if (variant == 0) bad["lifecycle_state"] = "EXECUTION_UNKNOWN";
        else {
            bad["state_revision"] = 2;
            if (variant == 1) bad["broker_trade_id"] = "";
            if (variant == 2) bad["broker_trade_id"] = "foreign";
            if (variant == 3) bad["account_id"] = 12;
        }
        corrupt(s, "ts_physical_trades", "700", bad.dump());
        EXPECT_EQ(s.notification(e.notification_id).kind, Kind::STORAGE_ERROR);
        EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
        { auto unit = s.begin(); EXPECT_EQ(unit.acknowledge_notification(receipt(e)).kind, Kind::STORAGE_ERROR);
          EXPECT_FALSE(unit.commit().succeeded()); }
    }
}
TEST(TradingSystemBatch7EA, AbortBeforeCanonicalCommitRollsBackBothFactsAndOutbox) {
    Database db;
    { ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
      { auto u = s.begin(); ASSERT_EQ(u.record_physical_settlement(transition()).kind, Kind::APPLIED); }
      EXPECT_FALSE(s.settlement(900).found()); EXPECT_TRUE(s.pending_notifications("history.v1").values.empty()); }
    ts::TradingSystemStorage s(db.config());
    EXPECT_FALSE(s.settlement(900).found()); EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
    settle(s); EXPECT_EQ(s.pending_notifications("history.v1").values.at(0).sequence, 1U);
}
TEST(TradingSystemBatch7EA, ValidationFailurePoisonsCanonicalUnitOfWork) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
    auto t = transition(); t.journal.idempotency_key = std::string(129, 'x');
    { auto u = s.begin(); const auto result = u.record_physical_settlement(t);
      EXPECT_TRUE(result.kind == Kind::INVALID_ARGUMENT || result.kind == Kind::STORAGE_ERROR) << result.message;
      EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_FALSE(s.settlement(900).found()); EXPECT_FALSE(s.journal_by_key(t.journal.idempotency_key).found());
    EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
}
TEST(TradingSystemBatch7EA, OversizeEnvelopeAbortsCanonicalAndNotification) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
    auto t = transition(); t.physical_trade->broker_trade_id = std::string(ts::notification_max_bytes, 'b');
    { auto u = s.begin(); EXPECT_EQ(u.record_physical_settlement(t).kind, Kind::INVALID_ARGUMENT);
      EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_FALSE(s.settlement(900).found());
    EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
}
TEST(TradingSystemBatch7EA, DuplicateCanonicalSettlementDoesNotPublishAgain) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto bytes = s.pending_notifications("history.v1").values.at(0).bytes;
    { auto u = s.begin(); EXPECT_EQ(u.record_physical_settlement(transition()).kind, Kind::DUPLICATE);
      EXPECT_EQ(u.commit().kind, Kind::APPLIED); }
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
    EXPECT_EQ(s.pending_notifications("history.v1").values.at(0).bytes, bytes);
}
TEST(TradingSystemBatch7EA, TargetFailureBeforeCommitLeavesNoReceiptAndRemainsPending) {
    Database db, target; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    { HistoryTarget t(target); EXPECT_EQ(t.apply(e.bytes, false).kind, Kind::STORAGE_ERROR); EXPECT_EQ(t.count(), 0U); }
    HistoryTarget t(target); EXPECT_EQ(t.apply(e.bytes).kind, Kind::APPLIED); EXPECT_EQ(t.count(), 1U);
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
}
TEST(TradingSystemBatch7EA, RestartAfterTargetCommitBeforeAckReturnsDurableDuplicate) {
    Database db, target; std::string bytes;
    { ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
      bytes = s.pending_notifications("history.v1").values.at(0).bytes;
      HistoryTarget t(target); ASSERT_EQ(t.apply(bytes).kind, Kind::APPLIED); }
    ts::TradingSystemStorage s(db.config()); HistoryTarget t(target);
    const auto replay = s.pending_notifications("history.v1");
    ASSERT_EQ(replay.values.at(0).bytes, bytes);
    const auto applied = t.apply(bytes); ASSERT_EQ(applied.kind, Kind::DUPLICATE); ASSERT_TRUE(applied.value);
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(*applied.value).kind, Kind::APPLIED);
      EXPECT_EQ(u.commit().kind, Kind::APPLIED); }
    EXPECT_EQ(t.count(), 1U); EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
    EXPECT_EQ(s.notification(applied.value->notification_id).value->bytes, bytes);
}
TEST(TradingSystemBatch7EA, AckAbortAndShutdownKeepPendingEvidence) {
    Database db, target; ts::ProjectionReceipt r;
    { ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
      HistoryTarget t(target); r = *t.apply(s.pending_notifications("history.v1").values.at(0).bytes).value;
      { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::APPLIED); } }
    { ts::TradingSystemStorage s(db.config()); EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
      auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::APPLIED); ASSERT_TRUE(u.commit().succeeded()); }
    ts::TradingSystemStorage s(db.config()); EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::DUPLICATE); EXPECT_TRUE(u.commit().succeeded()); }
    r.target_receipt_id += "-conflict";
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::CONFLICT); EXPECT_FALSE(u.commit().succeeded()); }
}
TEST(TradingSystemBatch7EA, ConsumerAcksAreIndependentAndCannotReleaseRisk) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); enable(s, "export.v1"); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    auto r = receipt(e);
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::APPLIED); ASSERT_TRUE(u.commit().succeeded()); }
    EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
    EXPECT_EQ(s.pending_notifications("export.v1").values.size(), 1U);
    EXPECT_EQ(s.reservation(500).value->state, ts::RiskReservationState::RESERVED);
    r.consumer_id = "export.v1";
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::CONFLICT); EXPECT_FALSE(u.commit().succeeded()); }
}
TEST(TradingSystemBatch7EA, ConflictingAckCannotDeletePending) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    auto r = receipt(s.pending_notifications("history.v1").values.at(0)); r.envelope_bytes += " ";
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(r).kind, Kind::CONFLICT); EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
}
TEST(TradingSystemBatch7EA, CorruptAckBindingFailsClosedInsteadOfHidingPendingEvidence) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    corrupt(s, "ts_outbox_acks", e.notification_id, nlohmann::json{
        {"source_namespace", e.source_namespace}, {"consumer_id", e.consumer_id},
        {"notification_id", "other"}, {"envelope_bytes", e.bytes},
        {"target_receipt_id", "receipt"}, {"target_revision", 1}}.dump());
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
}
TEST(TradingSystemBatch7EA, UnsupportedAndConflictingTargetPayloadsNeverAck) {
    Database db, target; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    HistoryTarget t(target); ASSERT_EQ(t.apply(e.bytes).kind, Kind::APPLIED);
    auto d = e.document; d["payload_version"] = 2;
    EXPECT_EQ(t.apply(d.dump()).kind, Kind::UNSUPPORTED_SCHEMA);
    d = e.document; d["payload"]["settlement"]["native_profit"]["units"] = 101;
    const auto payload = d.at("payload").dump(); d["payload_bytes"] = payload.size(); d["payload_digest"] = n::digest(payload);
    EXPECT_EQ(t.apply(d.dump()).kind, Kind::CONFLICT);
    EXPECT_EQ(t.count(), 1U); EXPECT_EQ(s.pending_notifications("history.v1").values.at(0).bytes, e.bytes);
}
TEST(TradingSystemBatch7EA, FinancialPayloadMustMatchImmutableSettlementAndPhysicalFacts) {
    const auto expect_rejected = [](const std::function<void(nlohmann::json&)>& mutate) {
        Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
        const auto e = s.pending_notifications("history.v1").values.at(0);
        auto document = e.document; mutate(document); refresh_payload(document);
        corrupt(s, "ts_outbox", e.notification_id, document.dump());
        EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
        const auto point = s.notification(e.notification_id).kind;
        EXPECT_TRUE(point == Kind::STORAGE_ERROR || point == Kind::CONFLICT);
    };
    expect_rejected([](nlohmann::json& d) {
        d["payload"]["settlement"]["native_profit"]["units"] = 101;
    });
    expect_rejected([](nlohmann::json& d) {
        d["payload"]["physical_trade"]["account_id"] = 12;
    });
    expect_rejected([](nlohmann::json& d) {
        d["payload"]["physical_trade"]["risk_scope_id"] = 1001;
    });
    expect_rejected([](nlohmann::json& d) {
        d["payload"]["settlement"]["settlement"]["trade_id"] = 701;
    });
    expect_rejected([](nlohmann::json& d) {
        d["source_namespace"] = "foreign.source";
    });
}
TEST(TradingSystemBatch7EA, PhysicalOutboxRetainsCrossCurrencyValuationAndFailedOpenEvidence) {
    {
        Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
        auto t = transition();
        t.settlement.valuation = ts::ValuationFact{CurrencyType::USD, CurrencyType::EUR,
            1, 1, 100, "test-fx", "fx-1", "EXACT_FIXED_POINT", true, 2};
        t.logical_currency = CurrencyType::EUR;
        { auto u = s.begin(); const auto result = u.record_physical_settlement(t);
          ASSERT_EQ(result.kind, Kind::APPLIED) << result.message; ASSERT_TRUE(u.commit().succeeded()); }
        const auto page = s.pending_notifications("history.v1");
        ASSERT_TRUE(page.succeeded()); ASSERT_EQ(page.values.size(), 1U);
        EXPECT_EQ(page.values[0].document.at("payload").at("settlement").at("native_profit").at("currency"), CurrencyType::USD);
        EXPECT_TRUE(page.values[0].document.at("payload").at("settlement").contains("valuation"));
    }
    {
        Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
        auto t = transition();
        t.settlement.settlement.kind = ts::OutcomeKind::REJECTED;
        t.settlement.settlement.evidence = ts::ExecutionEvidence::NOT_EXECUTED_PROVEN;
        t.settlement.settlement.net_profit.reset();
        t.settlement.native_profit = money(0);
        t.physical_trade->lifecycle_state = "REJECTED";
        t.physical_trade->broker_trade_id.clear();
        t.journal.payload = ts::detail::settlement_to_json(t.settlement.settlement);
        { auto u = s.begin(); const auto result = u.record_physical_settlement(t);
          ASSERT_EQ(result.kind, Kind::APPLIED) << result.message; ASSERT_TRUE(u.commit().succeeded()); }
        const auto page = s.pending_notifications("history.v1");
        ASSERT_TRUE(page.succeeded()); ASSERT_EQ(page.values.size(), 1U);
        EXPECT_EQ(page.values[0].document.at("payload").at("settlement").at("settlement").at("evidence"),
                  static_cast<int>(ts::ExecutionEvidence::NOT_EXECUTED_PROVEN));
    }
}
TEST(TradingSystemBatch7EA, MissingCanonicalFactFailsClosedDuringNotificationRead) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto event = s.pending_notifications("history.v1").values.at(0);
    corrupt(s, "ts_settlements", "900", "missing");
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
    EXPECT_EQ(s.notification(event.notification_id).kind, Kind::STORAGE_ERROR);
}
TEST(TradingSystemBatch7EA, BoundedPagesAdvanceOnlyWhenAckedAndPreserveAccountScope) {
    Database db; ts::TradingSystemStorage s(db.config()); enable(s);
    for (std::uint64_t i = 0; i < 66; ++i) { seed(s, i); settle(s, i); }
    const auto page = s.pending_notifications("history.v1"); ASSERT_TRUE(page.succeeded()); ASSERT_EQ(page.values.size(), 64U);
    EXPECT_EQ(s.pending_notifications("history.v1", 65).kind, Kind::INVALID_ARGUMENT);
    EXPECT_EQ(s.pending_notifications("history.v1", 0).kind, Kind::INVALID_ARGUMENT);
    EXPECT_EQ(s.pending_notifications("history.v1", 64, ts::notification_page_max_bytes + 1).kind, Kind::INVALID_ARGUMENT);
    EXPECT_EQ(s.pending_notifications("history.v1", 64, page.values[0].bytes.size() - 1).kind, Kind::INVALID_ARGUMENT);
    EXPECT_EQ(s.pending_notifications("history.v1", 64, page.values[0].bytes.size()).values.size(), 1U);
    for (std::size_t i = 0; i < page.values.size(); ++i) {
        EXPECT_EQ(page.values[i].document.at("payload").at("physical_trade").at("account_id"), 11 + i);
        EXPECT_EQ(page.values[i].document.at("payload").at("physical_trade").at("risk_scope_id"), 1000 + i);
        auto u = s.begin(); ASSERT_TRUE(u.acknowledge_notification(receipt(page.values[i])).succeeded()); ASSERT_TRUE(u.commit().succeeded());
    }
    const auto tail = s.pending_notifications("history.v1"); ASSERT_EQ(tail.values.size(), 2U);
    EXPECT_EQ(tail.values.front().sequence, 65U);
}
TEST(TradingSystemBatch7EA, DurableOptInDoesNotBackfillLegacyFactsOrAllowIdentityMutation) {
    Database db;
    { ts::TradingSystemStorage s(db.config()); seed(s); settle(s); enable(s);
      EXPECT_TRUE(s.pending_notifications("history.v1").values.empty()); }
    ts::TradingSystemStorage s(db.config()); seed(s, 1); settle(s, 1);
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
    { auto u = s.begin(); EXPECT_EQ(u.register_history_consumer("foreign", "history.v1").kind, Kind::CONFLICT); }
    { auto u = s.begin(); EXPECT_EQ(u.register_history_consumer("source.test", "late").kind, Kind::INVALID_STATE); }
    EXPECT_EQ(s.pending_notifications("unknown").kind, Kind::INVALID_ARGUMENT);
}
TEST(TradingSystemBatch7EA, ConsumerIdsAndConfigurationAreBoundedAndValidated) {
    Database db; ts::TradingSystemStorage s(db.config());
    for (const auto& id : {std::string{}, std::string(129, 'x'), std::string("\xff"), std::string("a\0b", 3)}) {
        auto u = s.begin(); EXPECT_EQ(u.register_history_consumer("source.test", id).kind, Kind::INVALID_ARGUMENT);
    }
    for (int i = 0; i < 8; ++i) enable(s, "dataset-" + std::to_string(i));
    { auto u = s.begin(); EXPECT_EQ(u.register_history_consumer("source.test", "ninth").kind, Kind::INVALID_ARGUMENT); }
}
TEST(TradingSystemBatch7EA, MaximumLengthConsumerFitsSmallPageStorageKeys) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s);
    const std::string consumer(128, 'c'); enable(s, consumer);
    auto t = transition();
    { auto u = s.begin(); const auto result = u.record_physical_settlement(t);
      ASSERT_EQ(result.kind, Kind::APPLIED) << result.message; ASSERT_TRUE(u.commit().succeeded()); }
    const auto page = s.pending_notifications(consumer); ASSERT_TRUE(page.succeeded()) << page.message;
    ASSERT_EQ(page.values.size(), 1U);
    auto u = s.begin(); const auto result = u.acknowledge_notification(receipt(page.values[0]));
    ASSERT_EQ(result.kind, Kind::APPLIED) << result.message;
    EXPECT_TRUE(u.commit().succeeded());
}
TEST(TradingSystemBatch7EA, LookupCollisionOnSecondConsumerRollsBackFirstConsumerAndCanonicalFact) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); enable(s, "export.v1");
    const auto t = transition();
    const auto id = n::identity("export.v1", t.journal.event_type, t.journal.idempotency_key, t.journal.state_revision);
    corrupt(s, "ts_outbox", id, "conflicting lookup occupant");
    { auto u = s.begin(); EXPECT_EQ(u.record_physical_settlement(t).kind, Kind::CONFLICT);
      EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_FALSE(s.settlement(900).found());
    EXPECT_TRUE(s.pending_notifications("history.v1").values.empty());
    EXPECT_TRUE(s.pending_notifications("export.v1").values.empty());
    EXPECT_EQ(s.notification(id).kind, Kind::STORAGE_ERROR);
}
TEST(TradingSystemBatch7EA, PhysicalEnvelopeRequiresPositiveIntegerTradeIds) {
    Database db;
    ts::TradingSystemStorage s(db.config());
    seed(s);
    enable(s);
    settle(s);
    const auto original = s.pending_notifications("history.v1").values.at(0).document;
    for (const auto* token : {"-1", "0", "false", "1.5", "18446744073709551616"}) {
        SCOPED_TRACE(token);
        const auto id = nlohmann::json::parse(token);
        auto d = original;
        d["payload"]["physical_trade"]["trade_id"] = id;
        refresh_payload(d);
        EXPECT_THROW(n::parse(d.dump()), std::exception);
        d = original;
        d["payload"]["settlement"]["settlement"]["trade_id"] = id;
        refresh_payload(d);
        EXPECT_THROW(n::parse(d.dump()), std::exception);
    }
}

TEST(TradingSystemBatch7EA, CodecRejectsNegativeFieldsFloatsAndInvalidUtf8) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto original = s.pending_notifications("history.v1").values.at(0).document;
    auto d = original; d["sequence"] = -1;
    EXPECT_THROW(n::parse(d.dump()), std::invalid_argument);
    d = original; d["payload"]["money"] = 1.5;
    const auto p = d.at("payload").dump(); d["payload_bytes"] = p.size(); d["payload_digest"] = n::digest(p);
    EXPECT_THROW(n::parse(d.dump()), std::invalid_argument);
    EXPECT_FALSE(n::identifier(std::string("\xff")));
}
TEST(TradingSystemBatch7EA, CorruptOrUnsupportedStorageFailsClosedWithoutPartialCanonicalCommit) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s);
    corrupt(s, "ts_outbox_meta", "config", R"({"version":2,"source_namespace":"source.test","consumers":["history.v1"]})");
    { auto u = s.begin(); EXPECT_EQ(u.record_physical_settlement(transition()).kind, Kind::UNSUPPORTED_SCHEMA); EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_FALSE(s.settlement(900).found());
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::UNSUPPORTED_SCHEMA);
    corrupt(s, "ts_outbox_meta", "config", "broken");
    { auto u = s.begin(); EXPECT_EQ(u.record_physical_settlement(transition()).kind, Kind::STORAGE_ERROR); EXPECT_FALSE(u.commit().succeeded()); }
    EXPECT_FALSE(s.settlement(900).found());
}
TEST(TradingSystemBatch7EA, UnsupportedStoredEnvelopeOrDanglingIndexRemainsPending) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s); enable(s); settle(s);
    const auto e = s.pending_notifications("history.v1").values.at(0);
    auto d = e.document; d["envelope_version"] = 2;
    corrupt(s, "ts_outbox", e.notification_id, d.dump());
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::UNSUPPORTED_SCHEMA);
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(receipt(e)).kind, Kind::UNSUPPORTED_SCHEMA); EXPECT_FALSE(u.commit().succeeded()); }
    corrupt(s, "ts_outbox", e.notification_id, e.bytes);
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 1U);
    corrupt(s, "ts_outbox_pending", n::pending_key("history.v1", e.sequence), "missing");
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
}
TEST(TradingSystemBatch7EA, LogicalCompletionPublishesAtomicallyOnceWithoutHistoryCopy) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s, 0, true); enable(s);
    auto t = transition();
    ts::ExecutionGroupAggregator aggregate(41, {80, 1}, {700}, CurrencyType::USD);
    ASSERT_EQ(aggregate.apply(t.settlement.settlement), ts::ProgressionResult::APPLIED);
    ts::SeriesCheckpoint checkpoint;
    checkpoint.series = {12, 7, 1, 1}; checkpoint.status = ts::SeriesStatus::ACTIVE;
    checkpoint.receipts = {t.settlement.settlement}; checkpoint.used_intents = {41};
    checkpoint.used_intent_keys = {"intent-41"}; checkpoint.current_outcome = aggregate.outcome();
    t.series = checkpoint;
    auto r = *s.reservation(500).value; r.state = ts::RiskReservationState::SETTLED; r.state_revision = 1; t.reservation = r;
    t.money_management = ts::MoneyManagementStateRecord{"mm.alpha", "test-state", 1, 1, 900, {{"step", 1}}};
    { auto u = s.begin(); const auto result = u.apply_settlement_atomic(t); ASSERT_EQ(result.kind, Kind::APPLIED) << result.message;
      ASSERT_TRUE(u.commit().succeeded()); }
    auto page = s.pending_notifications("history.v1"); ASSERT_EQ(page.values.size(), 2U);
    EXPECT_EQ(page.values[1].document.at("payload_type"), "EXECUTION_GROUP_COMPLETED");
    EXPECT_EQ(page.values[1].document.at("payload").at("series_revision"), 1);
    EXPECT_FALSE(page.values[1].document.at("payload").contains("receipts"));
    { auto u = s.begin(); EXPECT_EQ(u.apply_settlement_atomic(t).kind, Kind::DUPLICATE); EXPECT_TRUE(u.commit().succeeded()); }
    EXPECT_EQ(s.pending_notifications("history.v1").values.size(), 2U);
}
TEST(TradingSystemBatch7EA, GroupCompletionPayloadMustMatchCanonicalJournalAndRosterFacts) {
    Database db; ts::TradingSystemStorage s(db.config()); seed(s, 0, true); enable(s);
    auto t = transition();
    ts::ExecutionGroupAggregator aggregate(41, {80, 1}, {700}, CurrencyType::USD);
    ASSERT_EQ(aggregate.apply(t.settlement.settlement), ts::ProgressionResult::APPLIED);
    ts::SeriesCheckpoint checkpoint;
    checkpoint.series = {12, 7, 1, 1}; checkpoint.status = ts::SeriesStatus::ACTIVE;
    checkpoint.receipts = {t.settlement.settlement}; checkpoint.used_intents = {41};
    checkpoint.used_intent_keys = {"intent-41"}; checkpoint.current_outcome = aggregate.outcome();
    t.series = checkpoint;
    auto r = *s.reservation(500).value; r.state = ts::RiskReservationState::SETTLED; r.state_revision = 1; t.reservation = r;
    t.money_management = ts::MoneyManagementStateRecord{"mm.alpha", "test-state", 1, 1, 900, {{"step", 1}}};
    { auto u = s.begin(); const auto result = u.apply_settlement_atomic(t);
      ASSERT_TRUE(result.succeeded()) << result.message; ASSERT_TRUE(u.commit().succeeded()); }
    const auto page = s.pending_notifications("history.v1"); ASSERT_EQ(page.values.size(), 2U);
    const auto group = page.values[1];
    auto document = group.document;
    document["payload"]["outcome"]["completed_members"] = 0;
    refresh_payload(document);
    corrupt(s, "ts_outbox", group.notification_id, document.dump());
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
    EXPECT_EQ(s.notification(group.notification_id).kind, Kind::STORAGE_ERROR);
}
ts::DurableNotification complete_group(ts::TradingSystemStorage& s) {
    seed(s, 0, true); enable(s);
    auto t = transition();
    ts::ExecutionGroupAggregator aggregate(41, {80, 1}, {700}, CurrencyType::USD);
    EXPECT_EQ(aggregate.apply(t.settlement.settlement), ts::ProgressionResult::APPLIED);
    ts::SeriesCheckpoint checkpoint;
    checkpoint.series = {12, 7, 1, 1}; checkpoint.status = ts::SeriesStatus::ACTIVE;
    checkpoint.receipts = {t.settlement.settlement}; checkpoint.used_intents = {41};
    checkpoint.used_intent_keys = {"intent-41"}; checkpoint.current_outcome = aggregate.outcome();
    t.series = checkpoint;
    auto r = *s.reservation(500).value;
    r.state = ts::RiskReservationState::SETTLED; r.state_revision = 1; t.reservation = r;
    t.money_management = ts::MoneyManagementStateRecord{"mm.alpha", "test-state", 1, 1, 900, {{"step", 1}}};
    { auto u = s.begin(); const auto result = u.apply_settlement_atomic(t);
      EXPECT_TRUE(result.succeeded()) << result.message; EXPECT_TRUE(u.commit().succeeded()); }
    return s.pending_notifications("history.v1").values.at(1);
}
void reject_group_mutation(ts::TradingSystemStorage& s, const ts::DurableNotification& group,
                           const std::function<void(nlohmann::json&)>& mutate) {
    auto document = group.document; mutate(document); refresh_payload(document);
    const auto altered = n::parse(document.dump());
    corrupt(s, "ts_outbox", group.notification_id, altered.bytes);
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
    EXPECT_EQ(s.notification(group.notification_id).kind, Kind::STORAGE_ERROR);
    auto u = s.begin();
    EXPECT_EQ(u.acknowledge_notification(receipt(altered)).kind, Kind::STORAGE_ERROR);
    EXPECT_FALSE(u.commit().succeeded());
}
TEST(TradingSystemBatch7EA, GroupRejectsAnEarlierMoneyManagementRevision) {
    Database db; ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
    reject_group_mutation(s, group, [](nlohmann::json& d) { d["payload"]["mm_revision"] = 0; });
}
TEST(TradingSystemBatch7EA, GroupRejectsAnotherMoneyManagementInstance) {
    Database db; ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
    { auto u = s.begin(); EXPECT_TRUE(u.put_money_management(
        {"mm.foreign", "test-state", 1, 0, 0, {{"step", 0}}}, 0).succeeded());
      EXPECT_TRUE(u.put_money_management(
        {"mm.foreign", "test-state", 1, 1, 900, {{"step", 1}}}, 0).succeeded());
      EXPECT_TRUE(u.commit().succeeded()); }
    reject_group_mutation(s, group, [](nlohmann::json& d) { d["payload"]["mm_instance_id"] = "mm.foreign"; });
}
TEST(TradingSystemBatch7EA, GroupRejectsAnotherSeries) {
    Database db; ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
    auto foreign = *s.series(12).value; foreign.series.series_id = 13;
    { auto u = s.begin(); auto initial = foreign; initial.series.state_revision = 0;
      EXPECT_TRUE(u.put_series(initial, 0).succeeded());
      EXPECT_TRUE(u.put_series(foreign, 0).succeeded()); EXPECT_TRUE(u.commit().succeeded()); }
    reject_group_mutation(s, group, [](nlohmann::json& d) { d["payload"]["series_id"] = 13; });
}
TEST(TradingSystemBatch7EA, OldGroupBindingSurvivesProjectionAdvancesAndRestart) {
    Database db; std::string id, bytes;
    {
        ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
        id = group.notification_id; bytes = group.bytes;
        for (std::uint64_t revision = 1; revision < 32; ++revision) {
            auto series = *s.series(12).value; ++series.series.state_revision;
            auto mm = *s.money_management("mm.alpha").value; ++mm.state_revision;
            mm.payload = {{"step", revision}};
            auto u = s.begin();
            ASSERT_TRUE(u.put_series(series, revision).succeeded());
            ASSERT_TRUE(u.put_money_management(mm, revision).succeeded());
            ASSERT_TRUE(u.commit().succeeded());
        }
    }
    ts::TradingSystemStorage s(db.config());
    const auto restored = s.notification(id); ASSERT_TRUE(restored.found()) << restored.message;
    EXPECT_EQ(restored.value->bytes, bytes);
    EXPECT_EQ(s.pending_notifications("history.v1").values.at(1).bytes, bytes);
    auto u = s.begin(); EXPECT_TRUE(u.acknowledge_notification(receipt(*restored.value)).succeeded());
    EXPECT_TRUE(u.commit().succeeded());
}
TEST(TradingSystemBatch7EA, MissingOrUnsupportedHistoricalAnchorCannotBeInventedFromCurrentState) {
    Database db; ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
    const auto key = "completion:" + group.document.at("canonical_event_id").dump();
    mdbxc::KeyValueTable<std::string, std::string> metadata(s.connection(), "ts_outbox_meta");
    { auto txn = s.connection()->transaction(mdbxc::TransactionMode::WRITABLE);
      metadata.erase(key, txn); txn.commit(); }
    EXPECT_EQ(s.notification(group.notification_id).kind, Kind::STORAGE_ERROR);
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
    { auto u = s.begin(); EXPECT_EQ(u.acknowledge_notification(receipt(group)).kind, Kind::STORAGE_ERROR);
      EXPECT_FALSE(u.commit().succeeded()); }
    corrupt(s, "ts_outbox_meta", key, R"({"version":2})");
    EXPECT_EQ(s.notification(group.notification_id).kind, Kind::UNSUPPORTED_SCHEMA);
}
TEST(TradingSystemBatch7EA, GroupRejectsWrongTerminalEvidenceIndex) {
    Database db; ts::TradingSystemStorage s(db.config()); const auto group = complete_group(s);
    reject_group_mutation(s, group, [](nlohmann::json& d) { d["payload"]["terminal_evidence_index"] = "81"; });
}
TEST(TradingSystemBatch7EA, MultiMemberCompletionRequiresEveryTerminalIndexEntry) {
    Database db; ts::TradingSystemStorage s(db.config());
    auto first = transition(); auto second = transition();
    second.settlement.settlement.settlement_id = 901; second.settlement.settlement.trade_id = 701;
    second.journal.event_id = 1002; second.journal.idempotency_key = "settlement-901";
    second.journal.payload = ts::detail::settlement_to_json(second.settlement.settlement);
    second.physical_trade->trade_id = 701; second.physical_trade->account_id = 12;
    second.physical_trade->risk_scope_id = 1001; second.physical_trade->broker_trade_id = "broker-701";
    ts::ExecutionRosterRecord roster; roster.group_id = 80; roster.intent_id = 41; roster.expected_members = 2;
    auto u = s.begin();
    for (std::uint64_t i = 0; i < 2; ++i) {
        ts::ReservationRecord r;
        r.reservation_id = 500 + i; r.risk_scope_id = 1000 + i; r.execution_group = {80, 2};
        r.cardinality = ts::ExecutionCardinality::SPLIT_GROUP; r.stake = money(50); r.potential_risk = money(50);
        r.intent_id = 41; r.idempotency_key = "risk-" + std::to_string(i);
        ASSERT_TRUE(u.put_reservation(r, 0).succeeded());
        auto p = i == 0 ? *first.physical_trade : *second.physical_trade;
        p.lifecycle_state = "ADMITTED"; p.state_revision = 0; p.broker_trade_id.clear();
        ASSERT_TRUE(u.put_physical_trade(p, 0).succeeded());
        roster.members.push_back({p.trade_id, p.account_id, p.risk_scope_id, money(50)});
        roster.reservation_bindings.push_back({p.trade_id, r.reservation_id, r.risk_scope_id,
            r.stake, r.potential_risk, r.idempotency_key});
    }
    ASSERT_TRUE(u.put_roster(roster).succeeded());
    ts::SeriesCheckpoint checkpoint;
    checkpoint.series = {12, 7, 0, 0}; checkpoint.status = ts::SeriesStatus::WAITING_OUTCOME;
    checkpoint.current_intent_id = 41; checkpoint.current_group_id = 80;
    checkpoint.used_intents = {41}; checkpoint.used_intent_keys = {"intent-41"};
    ASSERT_TRUE(u.put_series(checkpoint, 0).succeeded());
    ASSERT_TRUE(u.put_money_management({"mm.alpha", "test-state", 1, 0, 0, {{"step", 0}}}, 0).succeeded());
    ASSERT_TRUE(u.commit().succeeded()); enable(s);
    { auto unit = s.begin(); ASSERT_TRUE(unit.record_physical_settlement(first).succeeded());
      ASSERT_TRUE(unit.record_physical_settlement(second).succeeded()); ASSERT_TRUE(unit.commit().succeeded()); }
    ts::ExecutionGroupAggregator aggregate(41, {80, 2}, {700, 701}, CurrencyType::USD);
    ASSERT_EQ(aggregate.apply(first.settlement.settlement), ts::ProgressionResult::APPLIED);
    ASSERT_EQ(aggregate.apply(second.settlement.settlement), ts::ProgressionResult::APPLIED);
    checkpoint.series = {12, 7, 1, 1}; checkpoint.status = ts::SeriesStatus::ACTIVE;
    checkpoint.current_group_id = 0; checkpoint.current_intent_id = 0;
    checkpoint.receipts = {first.settlement.settlement, second.settlement.settlement};
    checkpoint.current_outcome = aggregate.outcome(); second.series = checkpoint;
    auto r = *s.reservation(501).value; r.state = ts::RiskReservationState::SETTLED; r.state_revision = 1;
    second.reservation = r;
    r = *s.reservation(500).value; r.state = ts::RiskReservationState::SETTLED; r.state_revision = 1;
    second.group_reservation_bindings.push_back({700, r, 0});
    second.money_management = ts::MoneyManagementStateRecord{"mm.alpha", "test-state", 1, 1, 901, {{"step", 1}}};
    { auto unit = s.begin(); const auto result = unit.apply_group_completion_atomic(second);
      ASSERT_TRUE(result.succeeded()) << result.message; ASSERT_TRUE(unit.commit().succeeded()); }
    auto page = s.pending_notifications("history.v1"); ASSERT_TRUE(page.succeeded()) << page.message;
    ASSERT_EQ(page.values.size(), 3U); const auto group = page.values.back();
    EXPECT_EQ(group.document.at("payload").at("outcome").at("completed_members"), 2);
    mdbxc::KeyValueTable<std::string, std::string> index(s.connection(), "ts_group_settlement_index");
    { auto txn = s.connection()->transaction(mdbxc::TransactionMode::WRITABLE);
      index.erase("80:901", txn); txn.commit(); }
    EXPECT_EQ(s.pending_notifications("history.v1").kind, Kind::STORAGE_ERROR);
    EXPECT_EQ(s.notification(group.notification_id).kind, Kind::STORAGE_ERROR);
    { auto unit = s.begin(); EXPECT_EQ(unit.acknowledge_notification(receipt(group)).kind, Kind::STORAGE_ERROR);
      EXPECT_FALSE(unit.commit().succeeded()); }
}
} // namespace

int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
