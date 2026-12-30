#include <gtest/gtest.h>
#include "SimulatorScenario.hpp"
#include <optionx_cpp/storages.hpp>
#include <optionx_cpp/trading_system.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>

namespace {

using namespace optionx;
namespace ts = optionx::trading_system;
namespace fs = std::filesystem;
using storage::SignalRecordDB;
using storage::TradeRecordDB;
using Scenario = optionx::test::SimulatorScenario;

constexpr std::int64_t start = 1'735'732'800'000;
constexpr TradeId high = TradeId{1} << 34;

ts::MoneyAmount usd(std::int64_t minor) { return {minor, 3, CurrencyType::USD}; }

class SimulatorHistory : public ::testing::Test {
protected:
    fs::path directory;

    void SetUp() override {
        const auto candidate = fs::current_path() / ("sim_history_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(fs::create_directory(candidate));
        directory = candidate;
    }

    void TearDown() override {
        if (directory.empty()) return;
        std::error_code error;
        fs::remove_all(directory, error);
        EXPECT_FALSE(error) << error.message();
    }

    mdbxc::Config config(const char* name) const {
        mdbxc::Config result;
        result.pathname = (directory / name).string();
        result.relative_to_exe = false;
        result.no_subdir = false;
        result.max_dbs = 16;
        return result;
    }
};

TEST_F(SimulatorHistory, OneSignalTwoPhysicalTradesRetainIdsAndStatsAcrossReopen) {
    SignalRecord signal;
    std::vector<TradeRecord> opened, closed;
    {
        TradeRecordDB trades(config("trades"));
        SignalRecordDB signals(config("signals"));
        ASSERT_TRUE(trades.is_open() && signals.is_open());
        // Advance the persistent allocator past uint32 without guessing IDs on submission.
        TradeRecord seed;
        seed.trade_id = high;
        seed.open_date = start - 1000;
        ASSERT_TRUE(trades.write(seed).ok());
        ASSERT_EQ(trades.clear(), storage::TradeRecordDBStatus::SUCCESS);

        Scenario s;
        auto settings = Scenario::config();
        settings->execution.open_delay_ms = 25;
        ASSERT_TRUE(s.start(std::move(settings)));
        ASSERT_TRUE(s.platform.advance_to(start));

        TradeSignal source;
        ASSERT_TRUE(signals.assign_signal_id(source));
        source.account_id = 17;
        source.platform_type = PlatformType::SIMULATOR;
        source.account_type = AccountType::DEMO;
        source.currency = CurrencyType::USD;
        source.symbol = "EURUSD";
        source.signal_name = "split-expiry";
        source.source_time_ms = start;
        source.option_type = OptionType::SPRINT;
        source.order_type = OrderType::BUY;
        source.amount = 10;
        source.duration = 1;
        signal = SignalRecord::from_signal(source);
        signal.create_date = start;
        signal.status = SignalStatus::RECEIVED;
        ASSERT_TRUE(signals.write(signal).ok());

        ts::TradeIntent intent;
        intent.intent_id = 71;
        intent.origin_signal_id = source.signal_id;
        intent.execution_group = {72, 2};
        intent.cardinality = ts::ExecutionCardinality::SPLIT_GROUP;
        intent.idempotency_key = "split-71";
        intent.request = source.to_trade_request();
        ts::RiskAdmissionConfig limits;
        limits.scope = {ts::RiskScopeKind::ACCOUNT, 17};
        limits.max_reserved_risk = usd(20'000);
        ts::RiskAdmission risk(limits);
        const auto balance = s.platform.account_snapshot()->available_minor;
        ASSERT_TRUE(risk.update_snapshot({ts::RiskAvailability::SUPPORTED, usd(balance), start, 1}).succeeded());
        const auto proposal = ts::RiskRequest::from_intent(intent, usd(10'000), usd(20'000));
        const auto admitted = risk.reserve(proposal, start);
        ASSERT_EQ(admitted.kind, ts::RiskAdmissionKind::ADMITTED);
        ASSERT_TRUE(admitted.reservation);
        EXPECT_EQ(risk.reserved_risk_units(), 20'000);

        std::vector<std::unique_ptr<TradeRequest>> orders;
        for (auto expiry : {1u, 2u}) {
            auto request = intent.request.clone_unique();
            request->duration = expiry;
            request->unique_id = 500 + expiry;
            ASSERT_TRUE(trades.assign_trade_id(*request));
            EXPECT_EQ(request->trade_id, high + expiry);
            signal.add_trade_id(request->trade_id);
            orders.push_back(std::move(request));
        }
        signal.status = SignalStatus::IN_PROGRESS;
        signal.accept_date = start;
        ASSERT_TRUE(signals.write(signal).ok());
        ts::ExecutionGroupAggregator group(intent.intent_id, intent.execution_group, signal.trade_ids,
                                            CurrencyType::USD, 3);
        ASSERT_TRUE(group.valid());
        ASSERT_TRUE(risk.commit(*admitted.reservation).succeeded());
        s.api.on_trade_result() = [&](auto request, auto result) {
            EXPECT_EQ(result->trade_id, request->trade_id);
            EXPECT_EQ(request->signal_id, signal.signal_id);
            auto& stage = result->trade_state == TradeState::OPEN_SUCCESS ? opened : closed;
            stage.push_back(TradeRecord::from_trade(*request, *result));
        };
        for (auto& request : orders) {
            ASSERT_TRUE(s.api.place_trade(std::move(request)));
        }
        s.base.process();
        EXPECT_TRUE(opened.empty());
        EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 20'000);
        s.feed->emit(start + 25, 10.00);
        ASSERT_TRUE(s.platform.advance_to(start + 25));
        ASSERT_EQ(opened.size(), 2u);
        EXPECT_NE(opened[0].option_hash, opened[1].option_hash);
        ASSERT_TRUE(trades.upsert_batch(opened).ok());
        s.feed->emit(start + 1025, 10.01);
        ASSERT_TRUE(s.platform.advance_to(start + 1025));
        ASSERT_EQ(closed.size(), 1u);
        EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 10'000);
        EXPECT_EQ(risk.reserved_risk_units(), 20'000);
        s.feed->emit(start + 2025, 10.00);
        ASSERT_TRUE(s.platform.advance_to(start + 2025));
        s.base.shutdown();
        ASSERT_EQ(closed.size(), 2u);
        ASSERT_EQ(closed[0].trade_state, TradeState::WIN);
        ASSERT_EQ(closed[1].trade_state, TradeState::STANDOFF);
        EXPECT_EQ(s.platform.account_snapshot()->balance_minor, balance + 8000);
        EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);

        ts::RiskSettlementEvidence proof;
        proof.reservation_id = admitted.reservation->reservation_id;
        proof.intent_id = intent.intent_id;
        proof.execution_group = intent.execution_group;
        for (std::size_t leg = 0; leg < closed.size(); ++leg) {
            const auto& row = closed[leg];
            ASSERT_EQ(row.trade_id, signal.trade_ids[leg]);
            ASSERT_EQ(row.option_hash, opened[leg].option_hash);
            ASSERT_DOUBLE_EQ(row.profit, leg == 0 ? 8 : 0);
            const auto outcome = row.trade_state == TradeState::WIN ? ts::OutcomeKind::WIN : ts::OutcomeKind::DRAW;
            const ts::TradeSettlement receipt{801 + leg, intent.intent_id, intent.execution_group.group_id,
                row.trade_id, outcome, ts::ExecutionEvidence::EXECUTED, usd(std::llround(row.profit * 1000))};
            ASSERT_EQ(group.apply(receipt), ts::ProgressionResult::APPLIED);
            EXPECT_EQ(group.apply(receipt), ts::ProgressionResult::DUPLICATE);
            EXPECT_EQ(group.outcome().final, leg == 1);
            proof.settlements.push_back(receipt);
        }
        auto late = proof.settlements.front();
        late.settlement_id = 900;
        late.kind = ts::OutcomeKind::LOSS;
        late.net_profit = usd(-10'000);
        EXPECT_EQ(group.apply(late), ts::ProgressionResult::MEMBER_ALREADY_TERMINAL);
        proof.outcome = group.outcome();
        ASSERT_EQ(proof.outcome.kind, ts::OutcomeKind::WIN);
        ASSERT_TRUE(proof.outcome.net_profit);
        EXPECT_EQ(proof.outcome.net_profit->units, 8000);
        ASSERT_TRUE(risk.settle(*admitted.reservation, proof).succeeded());
        EXPECT_EQ(risk.settle(*admitted.reservation, proof).kind, ts::RiskAdmissionKind::DUPLICATE);
        EXPECT_EQ(risk.reserved_risk_units(), 0);

        ASSERT_TRUE(trades.upsert_batch(closed).ok());
        signal.status = SignalStatus::COMPLETED;
        signal.outcome = SignalOutcome::WIN;
        signal.total_amount = closed[0].amount + closed[1].amount;
        signal.total_profit = closed[0].profit + closed[1].profit;
        signal.complete_date = closed.back().close_date;
        ASSERT_TRUE(signals.write(signal).ok());
        // Broker history does not echo the host's trade, signal or request keys.
        for (auto row : closed) {
            const auto id = row.trade_id;
            row.trade_id = 0;
            row.signal_id = 0;
            row.unique_id = 0;
            row.signal_name.clear();
            const auto replay = trades.reconcile_history(row);
            ASSERT_TRUE(replay.ok()) << replay.message;
            EXPECT_EQ(replay.record.trade_id, id);
            EXPECT_EQ(replay.record.signal_id, signal.signal_id);
        }
        EXPECT_FALSE(trades.reconcile_history(opened.front()).ok());
        EXPECT_EQ(trades.count(), 2u);
    }

    TradeRecordDB trades(config("trades"));
    SignalRecordDB signals(config("signals"));
    const auto restored = signals.find_by_signal_id(signal.signal_id);
    ASSERT_TRUE(restored.ok());
    EXPECT_EQ(restored.record.trade_ids, signal.trade_ids);
    EXPECT_EQ(restored.record.status, SignalStatus::COMPLETED);
    EXPECT_DOUBLE_EQ(restored.record.total_profit, 8);
    EXPECT_EQ(trades.get_trade_id(), high + 3);
    for (const auto& row : closed) {
        const auto owner = signals.find_by_trade_id(row.trade_id);
        ASSERT_TRUE(owner.ok());
        EXPECT_EQ(owner.record.signal_id, signal.signal_id);
        const auto found = trades.find_by_trade_id(row.trade_id);
        ASSERT_TRUE(found.ok());
        EXPECT_EQ(found.record.to_bytes(), row.to_bytes());
    }

    TradeRecordQuery list;
    auto& selection = list.selection;
    selection.time_field = TradeRecordTimeField::OPEN_DATE;
    selection.range_mode = TimeRangeMode::HALF_OPEN;
    selection.start_ms = start + 25;
    selection.stop_ms = start + 26;
    selection.filter.signal_ids = {signal.signal_id};
    selection.filter.signal_names = {signal.signal_name};
    selection.filter.account_types = {AccountType::DEMO};
    selection.filter.account_ids = {17};
    selection.filter.platform_types = {PlatformType::SIMULATOR};
    selection.filter.trade_currencies = {CurrencyType::USD};
    const auto rows = trades.find_records(list);
    ASSERT_TRUE(rows.ok());
    ASSERT_EQ(rows.records.size(), 2u);
    EXPECT_NE(rows.records[0].trade_id, rows.records[1].trade_id);
    TradeStatsQuery query;
    query.selection = selection;
    query.group_by = {TradeStatsGroup::SIGNAL_ID, TradeStatsGroup::SIGNAL_NAME,
                      TradeStatsGroup::ACCOUNT_ID, TradeStatsGroup::TRADE_CURRENCY};
    const auto report = trades.get_stats(query);
    ASSERT_TRUE(report.ok()) << report.message;
    const auto& stats = report.stats;
    EXPECT_EQ(stats.total.wins, 1u);
    EXPECT_EQ(stats.total.standoffs, 1u);
    EXPECT_DOUBLE_EQ(stats.total.winrate, 0.5);
    EXPECT_DOUBLE_EQ(stats.total.decisive_winrate, 1);
    EXPECT_DOUBLE_EQ(stats.total_profit, 8);
    EXPECT_DOUBLE_EQ(stats.average_profit, 4);
    EXPECT_TRUE(std::isinf(stats.profit_factor) && stats.profit_factor > 0);
    EXPECT_EQ(stats.by_signal_id.at(signal.signal_id).trades, 2u);
    EXPECT_DOUBLE_EQ(stats.by_signal.at(signal.signal_name).winrate, 0.5);
    EXPECT_DOUBLE_EQ(stats.by_account_id.at(17).total_profit, 8);
    EXPECT_DOUBLE_EQ(stats.by_currency.at(CurrencyType::USD).total_profit, 8);
    auto expect_empty = [&](TradeRecordSelection other) {
        query.selection = std::move(other);
        const auto result = trades.get_stats(query);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.stats.total.trades, 0u);
    };
    auto other = selection;
    other.filter.account_types = {AccountType::REAL};
    expect_empty(other);
    other = selection;
    other.filter.trade_currencies = {CurrencyType::EUR};
    expect_empty(other);
    other = selection;
    other.filter.signal_ids = {signal.signal_id + 1};
    expect_empty(other);
    other = selection;
    other.time_field = TradeRecordTimeField::PLACE_DATE;
    expect_empty(other);
}

TEST_F(SimulatorHistory, ConfirmedOpeningWithoutExpiryEvidenceRetainsRiskAfterRestart) {
    ts::RiskAdmissionConfig limits;
    limits.scope = {ts::RiskScopeKind::ACCOUNT, 17};
    limits.max_reserved_risk = usd(1235);
    ts::TradeIntent intent;
    intent.intent_id = 31;
    intent.execution_group = {32, 1};
    intent.cardinality = ts::ExecutionCardinality::EXACTLY_ONE;
    intent.idempotency_key = "expiry-31";
    const auto request = ts::RiskRequest::from_intent(intent, usd(1235), usd(1235));
    const ts::RiskAccountSnapshot snapshot{ts::RiskAvailability::SUPPORTED, usd(100'000), start, 1};
    std::uint64_t reservation_id = 0;
    const auto id = high + 5;
    std::string option_hash;
    {
        Scenario s;
        ASSERT_TRUE(s.start());
        ts::TradingSystemStorage journal(config("risk"));
        ts::RiskAdmission risk(limits);
        ASSERT_TRUE(risk.update_snapshot(snapshot).succeeded());
        const auto reserved = risk.reserve(request, start);
        ASSERT_TRUE(reserved.reservation);
        const auto submitted = risk.commit(*reserved.reservation);
        ASSERT_TRUE(submitted.reservation);
        const auto& token = *submitted.reservation;
        reservation_id = token.reservation_id;
        const ts::ReservationRecord durable{reservation_id, token.scope.scope_id, token.scope.kind,
            token.intent_id, token.execution_group, token.cardinality, token.stake, token.state,
            0, token.account_revision, token.potential_risk, token.idempotency_key};
        auto unit = journal.begin();
        ASSERT_TRUE(unit.put_reservation(durable, 0).succeeded());
        ASSERT_TRUE(unit.commit().succeeded());

        std::vector<TradeResult> events;
        s.api.on_trade_result() = [&](auto, auto result) { events.push_back(*result); };
        s.feed->emit(start, 10);
        ASSERT_TRUE(s.api.place_trade(Scenario::order(id)));
        ASSERT_TRUE(s.platform.advance_to(start));
        ASSERT_EQ(events.size(), 1u);
        ASSERT_EQ(events.front().trade_state, TradeState::OPEN_SUCCESS);
        option_hash = events.front().option_hash;
        ASSERT_FALSE(option_hash.empty());
        ASSERT_TRUE(s.platform.advance_to(start + 1000));
        s.feed->emit(start + 1000, 11); // Late receipt cannot settle or trigger a resend.
        ASSERT_TRUE(s.platform.advance_to(start + 1001));
        s.base.shutdown();
        ASSERT_EQ(events.size(), 2u);
        EXPECT_EQ(events.back().trade_state, TradeState::CHECK_ERROR);
        EXPECT_EQ(events.back().live_state, TradeState::IN_PROGRESS);
        EXPECT_EQ(events.back().trade_id, id);
        EXPECT_EQ(events.back().option_hash, option_hash);
        EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100'000);
        EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, risk.reserved_risk_units());

        auto checkpoint = journal.begin();
        const ts::PhysicalTradeRecord physical{id, intent.intent_id, intent.execution_group.group_id, 17, 17,
            ts::to_string(ts::ExecutionOperationState::RECONCILIATION_REQUIRED), option_hash};
        ASSERT_TRUE(checkpoint.put_physical_trade(physical, 0).succeeded());
        ASSERT_TRUE(checkpoint.commit().succeeded());
    }

    ts::TradingSystemStorage reopened(config("risk"));
    const auto stored = reopened.reservation(reservation_id);
    const auto physical = reopened.physical_trade(id);
    ASSERT_TRUE(stored.found() && physical.found());
    EXPECT_EQ(physical.value->broker_trade_id, option_hash);
    EXPECT_EQ(physical.value->intent_id, stored.value->intent_id);
    EXPECT_EQ(physical.value->lifecycle_state, "RECONCILIATION_REQUIRED");
    ASSERT_EQ(stored.value->state, ts::RiskReservationState::SUBMITTED);
    ts::RiskAdmission restored(limits);
    ASSERT_TRUE(restored.hydrate(snapshot, {stored.value->to_risk_reservation()}, reservation_id + 1).succeeded());
    const auto replay = restored.reserve(request, start + 1002);
    EXPECT_EQ(replay.kind, ts::RiskAdmissionKind::DUPLICATE);
    EXPECT_FALSE(replay.is_submission_admission());
    EXPECT_FALSE(restored.release(stored.value->to_risk_reservation()).succeeded());
    auto next = request;
    ++next.intent_id;
    ++next.execution_group.group_id;
    next.idempotency_key = "next";
    EXPECT_EQ(restored.reserve(next, start + 1002).reason, ts::RiskAdmissionReason::RISK_LIMIT_EXCEEDED);
    EXPECT_EQ(restored.reserved_risk_units(), 1235);
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
