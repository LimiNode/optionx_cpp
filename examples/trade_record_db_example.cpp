#include "example_utils.hpp"

#include <cstdint>
#include <iostream>
#include <string>

#include <optionx_cpp/storages.hpp>

namespace {

std::int64_t now_ms();
optionx::TradeRecord make_open_record(const optionx::TradeRequest& request,
                                      std::int64_t timestamp_ms);
optionx::TradeRecord make_closed_record(optionx::TradeRecord record,
                                        std::int64_t close_timestamp_ms);

} // namespace

int main() {
    // TradeRecordDB stores normalized trade lifecycle snapshots in an MDBX
    // environment. relative_to_exe keeps the example data next to the binary.
    mdbxc::Config config = optionx::storage::TradeRecordDB::default_config();
    config.pathname = "data/examples/trade_record_db_v2";
    config.max_dbs = 4;
    config.no_subdir = false;
    config.relative_to_exe = true;

    optionx::storage::TradeRecordDB db(config);
    if (!db.is_open()) {
        std::cerr << "TradeRecordDB is not open" << std::endl;
        return 1;
    }

    // Production code usually receives this request from a platform bridge or
    // trade manager. The DB can reserve a stable local trade_id before broker
    // execution starts.
    optionx::TradeRequest request;
    request.symbol = "EURUSD";
    request.signal_id = 42;
    request.signal_name = "mean-reversion";
    request.comment = "example trade";
    request.account_id = 7001;
    request.account_type = optionx::AccountType::DEMO;
    request.currency = optionx::CurrencyType::USD;
    request.option_type = optionx::OptionType::CLASSIC;
    request.order_type = optionx::OrderType::BUY;
    request.amount = 15.0;
    request.refund = 0.0;
    request.min_payout = 0.75;
    request.duration = 60;

    if (!db.assign_trade_id(request)) {
        std::cerr << "Failed to reserve trade ID" << std::endl;
        return 1;
    }

    // Upsert the initial open snapshot, then update the same logical trade when
    // the broker reports a terminal outcome.
    const auto open_timestamp = now_ms();
    auto open_record = make_open_record(request, open_timestamp);

    auto open_write = db.upsert(open_record);
    if (!open_write.ok()) {
        std::cerr << "Open record write failed: " << open_write.message << std::endl;
        return 1;
    }

    std::cout << "Reserved trade ID: " << request.trade_id << std::endl;
    std::cout << "Stored trade_id: " << open_write.record.trade_id << std::endl;

    auto found_by_id = db.find_by_trade_id(request.trade_id);
    if (found_by_id.ok()) {
        std::cout << "Found by trade ID, symbol: " << found_by_id.record.symbol << std::endl;
    }

    // Two physical legs of one signal, distinct account and local/broker IDs.
    const auto closed = make_closed_record(open_write.record, open_timestamp + 60000);
    auto second = closed;
    second.trade_id = db.get_trade_id();
    if (!second.trade_id) return 1;
    second.account_id = 7002;
    second.option_id = 123457;
    second.option_hash = "broker-order-123457";
    const auto written = db.upsert_batch({closed, second});
    if (!written.ok()) {
        std::cerr << "No snapshots committed: " << written.message << '\n';
        return 1;
    }

    optionx::TradeRecordQuery page;
    page.selection.stop_ms = open_timestamp + 1;
    page.selection.start_ms = page.selection.stop_ms - 7LL * 86400000;
    page.selection.time_field = optionx::TradeRecordTimeField::PLACE_DATE;
    page.selection.filter.signal_ids = {request.signal_id};
    page.selection.filter.trade_currencies = {optionx::CurrencyType::USD};
    page.selection.filter.excluded_symbols = {"BTCUSD"};
    page.limit = 20;
    page.ascending = false;
    const auto listed = db.find_records(page);
    if (!listed.ok()) {
        std::cerr << "Cannot read history: " << listed.message << '\n';
        return 1;
    }
    std::cout << "Weekly page by placement: " << listed.records.size() << '\n';

    // Reuse the week and predicates, not the page limit or order.
    optionx::TradeStatsQuery query;
    query.selection = page.selection;
    query.group_by = {optionx::TradeStatsGroup::SYMBOL, optionx::TradeStatsGroup::SIGNAL_NAME};
    // Both legs were placed before the cutoff but closed one minute later.
    // AUTO would prefer placement here. Use CLOSE_DATE for realized weekly results.
    using Time = optionx::TradeRecordTimeField;
    for (auto axis : {Time::PLACE_DATE, Time::CLOSE_DATE}) {
        query.selection.time_field = axis;
        const auto report = db.get_stats(query);
        if (!report.ok()) {
            std::cerr << "Statistics failed: " << report.message << '\n';
            return 1;
        }
        std::cout << (axis == Time::PLACE_DATE ? "Placed" : "Closed")
                  << " during the week: " << report.stats.total.trades << '\n';
        for (const auto& entry : report.stats.by_symbol) {
            const auto& rates = entry.second;
            std::cout << entry.first << " weekly net: " << rates.total_profit
                      << ", win rate: " << rates.winrate
                      << ", decisive win rate: " << rates.decisive_winrate
                      << ", loss rate: " << rates.lossrate
                      << ", standoff rate: " << rates.standoff_rate << '\n';
        }
    }

    std::cout << "Updated state to WIN, profit: " << written.records.front().profit << std::endl;

    // Reads are available both synchronously and through the buffered callback
    // path used by event-loop integrations.
    const auto at_placement = db.find_by_timestamp(open_record.place_date);
    if (!at_placement.ok()) return 1;
    std::cout << "Records at placement millisecond: " << at_placement.records.size() << std::endl;

    // The closed-range convenience call works with both history revisions.
    const auto week_start_ms = open_timestamp + 1 - 7LL * 86400000;
    auto history = db.find_range(week_start_ms, open_timestamp);
    if (!history.ok()) {
        std::cerr << "History read failed: " << history.message << '\n';
        return 1;
    }
    std::cout << "Records this week: " << history.records.size() << '\n';
    const auto stats = optionx::storage::TradeStatsCalculator::calc(history.records);
    for (const auto& entry : stats->by_symbol) {
        std::cout << entry.first << " win rate: " << entry.second.winrate << '\n';
    }

    bool callback_called = false;
    const auto queued = db.enqueue_find_by_trade_id(request.trade_id, [&](optionx::storage::TradeRecordDBReadResult result) {
        callback_called = true;
        if (result.ok()) {
            std::cout << "Buffered read callback, trade_id: " << result.record.trade_id << std::endl;
        }
    });
    if (queued != optionx::storage::TradeRecordDBStatus::SUCCESS) return 1;
    db.process();
    std::cout << "Buffered callback delivered: " << (callback_called ? "yes" : "no") << std::endl;

    db.shutdown();
    return 0;
}

namespace {

std::int64_t now_ms() {
    return optionx::examples::wall_clock_ms();
}

optionx::TradeRecord make_open_record(
        const optionx::TradeRequest& request,
        std::int64_t timestamp_ms) {
    optionx::TradeRecord record = optionx::TradeRecord::from_trade(request);
    record.place_date = timestamp_ms - 25;
    record.send_date = timestamp_ms - 10;
    record.open_date = timestamp_ms;
    record.close_date = timestamp_ms + request.duration * 1000;
    record.trade_state = optionx::TradeState::IN_PROGRESS;
    record.live_state = optionx::TradeState::IN_PROGRESS;
    record.option_id = 123456;
    record.option_hash = "broker-order-123456";
    record.open_price = 1.12345;
    record.payout = 0.82;
    record.set_open_balance(1000.00);
    record.mm_type = optionx::MmSystemType::MARTINGALE_SIGNAL;
    record.mm_step = 1;
    record.mm_group_id = 1001;
    record.mm_group_hash = "eurusd-demo-martingale";
    record.mm_group_name = "EURUSD demo martingale";
    record.mm_params_json = R"({"step":1,"multiplier":2.0})";
    record.decision_params_json = R"({"signalScore":0.74})";
    record.metadata_json = R"({"example":true})";
    return record;
}

optionx::TradeRecord make_closed_record(
        optionx::TradeRecord record,
        std::int64_t close_timestamp_ms) {
    record.close_date = close_timestamp_ms;
    record.close_price = 1.12410;
    record.trade_state = optionx::TradeState::WIN;
    record.live_state = optionx::TradeState::WIN;
    record.profit = record.amount * record.payout;
    record.set_close_balance(1012.30);
    return record;
}

} // namespace
