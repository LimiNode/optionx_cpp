#include <optionx_cpp/storages.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using optionx::TradeRecord;
using optionx::TradeRecordFilter;
using optionx::TradeRecordQuery;
using optionx::TradeRecordTimeField;
using optionx::TimeRangeMode;
using optionx::storage::TradeRecordDB;
using optionx::storage::TradeRecordDBStatus;
using optionx::storage::TradeRecordFilterMatcher;
using optionx::storage::TradeRecordStatusFixer;
using optionx::storage::TradeStatsCalculator;
using optionx::storage::TradeMetaStatsCalculator;
using optionx::storage::detail::selected_timestamp_ms;

bool contains_uid(const std::vector<TradeRecord>& records, std::int64_t uid) {
    return std::any_of(records.begin(), records.end(), [uid](const TradeRecord& record) {
        return record.unique_id == uid;
    });
}

void expect_series(
        const optionx::TradeSeriesStats& series,
        std::uint64_t max_win,
        std::uint64_t max_loss,
        std::uint64_t total_win,
        std::uint64_t total_loss,
        double avg_win,
        double avg_loss,
        std::uint64_t current,
        bool current_is_win) {
    EXPECT_EQ(series.max_win_series, max_win);
    EXPECT_EQ(series.max_loss_series, max_loss);
    EXPECT_EQ(series.total_win_series, total_win);
    EXPECT_EQ(series.total_loss_series, total_loss);
    EXPECT_DOUBLE_EQ(series.avg_win_series, avg_win);
    EXPECT_DOUBLE_EQ(series.avg_loss_series, avg_loss);
    EXPECT_EQ(series.current_series, current);
    EXPECT_EQ(series.current_is_win, current_is_win);
}

std::string unique_db_path(const std::string& name) {
    static std::atomic<std::uint64_t> counter{0};
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return "data/" + name + "_" + std::to_string(stamp) + "_" + std::to_string(counter.fetch_add(1));
}

mdbxc::Config make_config(const std::string& name) {
    mdbxc::Config config;
    config.pathname = unique_db_path(name);
    config.max_dbs = 4;
    config.no_subdir = false;
    config.relative_to_exe = true;
    return config;
}

TradeRecord make_win_record(
    std::int64_t uid,
    std::int64_t open_date,
    double amount = 10.0,
    double profit = 8.2,
    const std::string& symbol = "EURUSD",
    optionx::TradeState state = optionx::TradeState::WIN) {
    TradeRecord record;
    record.unique_id = uid;
    record.account_id = 7001;
    record.option_id = 1000 + uid;
    record.platform_type = optionx::PlatformType::INTRADE_BAR;
    record.account_type = optionx::AccountType::DEMO;
    record.currency = optionx::CurrencyType::USD;
    record.symbol = symbol;
    record.signal_name = "test-signal";
    record.option_type = optionx::OptionType::CLASSIC;
    record.order_type = (uid % 2 == 0) ? optionx::OrderType::BUY : optionx::OrderType::SELL;
    record.amount = amount;
    record.payout = 0.82;
    record.profit = profit;
    record.set_open_balance(1000.0);
    record.set_close_balance(1000.0 + profit);
    record.trade_state = state;
    record.open_price = 1.12345;
    record.close_price = 1.12400;
    record.delay = 30;
    record.ping = 15;
    record.place_date = open_date;
    record.send_date = open_date;
    record.open_date = open_date;
    record.close_date = open_date + 60000;
    record.duration = 60;
    record.mm_step = (uid == 1) ? 0 : 1;
    return record;
}

} // namespace

TEST(TradeRecordFilterMatcherTest, MatchesBySymbol) {
    TradeRecord rec = make_win_record(1, 100000, 10.0, 8.2, "EURUSD");

    TradeRecordQuery query;
    query.selection.filter.symbols = {"EURUSD"};
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.filter.symbols.clear();
    query.selection.filter.symbols = {"GBPUSD"};
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeRecordFilterMatcherTest, MatchesBySignalId) {
    TradeRecord rec = make_win_record(1, 100000);
    rec.signal_id = 7007;

    TradeRecordQuery query;
    query.selection.filter.signal_ids = {7007};
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.filter.signal_ids.clear();
    query.selection.filter.signal_ids = {7008};
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeRecordFilterMatcherTest, MatchesByPlatformAndState) {
    TradeRecord rec = make_win_record(1, 100000);
    rec.platform_type = optionx::PlatformType::INTRADE_BAR;
    rec.trade_state = optionx::TradeState::WIN;

    TradeRecordQuery query;
    query.selection.filter.platform_types = {optionx::PlatformType::INTRADE_BAR};
    query.selection.filter.trade_states = {optionx::TradeState::WIN};
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.filter.trade_states.clear();
    query.selection.filter.trade_states = {optionx::TradeState::LOSS};
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeRecordFilterMatcherTest, MatchesByAmountRange) {
    TradeRecord rec = make_win_record(1, 100000, 15.0);

    TradeRecordQuery query;
    query.selection.filter.min_amount = 10.0;
    query.selection.filter.max_amount = 20.0;
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.filter.min_amount = 20.0;
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeRecordFilterMatcherTest, OptionalRangeBoundsDistinguishUnsetFromZero) {
    TradeRecordFilter filter;
    EXPECT_FALSE(filter.max_profit.has_value());

    filter.max_profit = 0.0;
    ASSERT_TRUE(filter.max_profit.has_value());
    EXPECT_DOUBLE_EQ(*filter.max_profit, 0.0);

    filter.max_profit.reset();
    EXPECT_FALSE(filter.max_profit.has_value());
}

TEST(TradeRecordFilterMatcherTest, MatchesZeroAndNegativeProfitRange) {
    TradeRecord loss = make_win_record(1, 100000, 10.0, -5.0);
    TradeRecord standoff = make_win_record(2, 100000, 10.0, 0.0);
    TradeRecord win = make_win_record(3, 100000, 10.0, 2.0);

    TradeRecordQuery query;
    query.selection.filter.max_profit = 0.0;
    EXPECT_TRUE(TradeRecordFilterMatcher::match(loss, query));
    EXPECT_TRUE(TradeRecordFilterMatcher::match(standoff, query));
    EXPECT_FALSE(TradeRecordFilterMatcher::match(win, query));

    query.selection.filter.min_profit = -10.0;
    query.selection.filter.max_profit = -1.0;
    EXPECT_TRUE(TradeRecordFilterMatcher::match(loss, query));
    EXPECT_FALSE(TradeRecordFilterMatcher::match(standoff, query));
    EXPECT_FALSE(TradeRecordFilterMatcher::match(win, query));
}

TEST(TradeRecordFilterMatcherTest, MatchesZeroLatencyRange) {
    TradeRecord immediate = make_win_record(1, 100000);
    immediate.ping = 0;
    immediate.delay = 0;

    TradeRecord delayed = make_win_record(2, 100000);
    delayed.ping = 1;
    delayed.delay = 1;

    TradeRecordQuery query;
    query.selection.filter.max_ping = 0;
    query.selection.filter.max_delay = 0;

    EXPECT_TRUE(TradeRecordFilterMatcher::match(immediate, query));
    EXPECT_FALSE(TradeRecordFilterMatcher::match(delayed, query));
}

TEST(TradeRecordFilterMatcherTest, OnlyTerminalFilter) {
    TradeRecord rec = make_win_record(1, 100000, 10.0, 8.2, "EURUSD", optionx::TradeState::IN_PROGRESS);

    TradeRecordQuery query;
    query.selection.filter.only_terminal = true;
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));

    rec.trade_state = optionx::TradeState::WIN;
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeRecordFilterMatcherTest, TimeRangeClosedAndHalfOpen) {
    TradeRecord rec = make_win_record(1, 100000);

    TradeRecordQuery query;
    query.selection.start_ms = 50000;
    query.selection.stop_ms = 100000;
    query.selection.range_mode = TimeRangeMode::CLOSED;
    query.selection.time_field = TradeRecordTimeField::OPEN_DATE;
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.range_mode = TimeRangeMode::HALF_OPEN;
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query)); // 100000 >= 100000
}

TEST(TradeRecordFilterMatcherTest, NamedZoneUsesDstForHourFilter) {
    TradeRecord rec = make_win_record(
        1,
        time_shield::to_timestamp_ms(2026, 7, 1, 12, 0, 0));

    TradeRecordQuery query;
    query.selection.time_zone = optionx::TradeTimeZone::named(time_shield::CET);
    query.selection.filter.hours = {14};
    EXPECT_TRUE(TradeRecordFilterMatcher::match(rec, query));

    query.selection.time_zone = optionx::TradeTimeZone::fixed_offset(time_shield::SEC_PER_HOUR);
    EXPECT_FALSE(TradeRecordFilterMatcher::match(rec, query));
}

TEST(TradeTimeZoneTest, RepeatedDstHourHasDistinctUtcBuckets) {
    const auto tz = optionx::TradeTimeZone::named(time_shield::CET);

    const auto first = time_shield::to_timestamp_ms(2026, 10, 25, 0, 30, 0);
    const auto second = time_shield::to_timestamp_ms(2026, 10, 25, 1, 30, 0);

    EXPECT_EQ(
        tz.start_of_local_hour_utc_ms(first),
        time_shield::to_timestamp_ms(2026, 10, 25, 0, 0, 0));
    EXPECT_EQ(
        tz.start_of_local_hour_utc_ms(second),
        time_shield::to_timestamp_ms(2026, 10, 25, 1, 0, 0));
    EXPECT_NE(
        tz.start_of_local_hour_utc_ms(first),
        tz.start_of_local_hour_utc_ms(second));
}

TEST(TradeRecordStatusFixerTest, MarksStaleAsCheckError) {
    std::vector<TradeRecord> records;
    // Terminal trade at 1000000
    records.push_back(make_win_record(1, 0, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.back().close_date = 1000000;
    records.back().open_date = 900000;
    // Stuck trade
    records.push_back(make_win_record(2, 0, 10.0, 0.0, "EURUSD", optionx::TradeState::OPEN_SUCCESS));
    records.back().open_date = 800000;
    records.back().close_date = 850000;
    records.back().duration = 60;

    // wait_status_ms = 100000 -> stale_border = 1000000 - 100000 = 900000
    // open_date=800000 + 60*1000 = 860000 < 900000 -> CHECK_ERROR
    TradeRecordStatusFixer::fix_stale_statuses(records, 100000);

    EXPECT_EQ(records[0].trade_state, optionx::TradeState::WIN);
    EXPECT_EQ(records[1].trade_state, optionx::TradeState::CHECK_ERROR);
}

TEST(TradeRecordStatusFixerTest, ClassicExpiryTakesPriorityOverShorterDuration) {
    using State = optionx::TradeState;
    TradeRecord pending;
    pending.option_type = optionx::OptionType::CLASSIC;
    pending.trade_state = State::IN_PROGRESS;
    pending.open_date = 1712345600125;
    pending.duration = 60;
    pending.close_date = pending.open_date + 600000;
    TradeRecord terminal;
    terminal.trade_state = State::WIN;
    terminal.close_date = pending.open_date + 120000;
    std::vector<TradeRecord> rows{pending, pending, terminal};
    rows[1].close_date = 0;
    TradeRecordStatusFixer::fix_stale_statuses(rows, 30000);
    EXPECT_EQ(rows[0].trade_state, State::IN_PROGRESS);
    EXPECT_EQ(rows[1].trade_state, State::CHECK_ERROR);
    rows.back().close_date = pending.close_date + 30000;
    TradeRecordStatusFixer::fix_stale_statuses(rows, 30000);
    EXPECT_EQ(rows[0].trade_state, State::IN_PROGRESS);
    ++rows.back().close_date;
    TradeRecordStatusFixer::fix_stale_statuses(rows, 30000);
    EXPECT_EQ(rows[0].trade_state, State::CHECK_ERROR);
}

TEST(TradeRecordStatusFixerTest, CallbackResolvesStaleTrade) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 0, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.back().close_date = 1000000;
    records.back().open_date = 900000;

    records.push_back(make_win_record(2, 0, 10.0, 0.0, "EURUSD", optionx::TradeState::OPEN_SUCCESS));
    records.back().open_date = 800000;
    records.back().close_date = 850000;
    records.back().duration = 60;

    auto resolver = [](const TradeRecord& rec) -> optionx::TradeResult {
        optionx::TradeResult result;
        result.trade_state = optionx::TradeState::WIN;
        result.profit = 8.0;
        result.close_date = rec.close_date;
        return result;
    };

    TradeRecordStatusFixer::fix_stale_statuses(records, 100000, resolver);

    EXPECT_EQ(records[1].trade_state, optionx::TradeState::WIN);
    EXPECT_DOUBLE_EQ(records[1].profit, 8.0);
    EXPECT_EQ(records[1].close_date, 850000);
}

TEST(TradeRecordDBTest, FindRecordsWithSymbolFilter) {
    const auto config = make_config("find_records_filter");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    auto r1 = db.upsert(make_win_record(1, 1712345600100, 10.0, 8.2, "EURUSD"));
    auto r2 = db.upsert(make_win_record(2, 1712345600200, 10.0, 8.2, "GBPUSD"));
    auto r3 = db.upsert(make_win_record(3, 1712345600300, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    ASSERT_TRUE(r1.ok());
    ASSERT_TRUE(r2.ok());
    ASSERT_TRUE(r3.ok());

    TradeRecordQuery query;
    query.selection.start_ms = 0;
    query.selection.stop_ms = std::numeric_limits<std::int64_t>::max();
    query.selection.filter.symbols = {"EURUSD"};

    auto result = db.find_records(query);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.records.size(), 2u);
    EXPECT_EQ(result.records[0].symbol, "EURUSD");
    EXPECT_EQ(result.records[1].symbol, "EURUSD");
}

TEST(TradeRecordDBTest, FindRecordsWithTimeFieldAndLimit) {
    const auto config = make_config("find_records_limit");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(db.upsert(make_win_record(i + 1, 1712345600100 + i * 1000)).ok());
    }

    TradeRecordQuery query;
    query.selection.start_ms = 0;
    query.selection.stop_ms = std::numeric_limits<std::int64_t>::max();
    query.limit = 3;
    query.ascending = true;

    auto result = db.find_records(query);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.records.size(), 3u);
}

TEST(TradeRecordDBTest, FindTodayReturnsEmptyWhenNoTrades) {
    const auto config = make_config("find_today_empty");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    auto result = db.find_today(now, 0);
    ASSERT_TRUE(result.ok());
    EXPECT_TRUE(result.records.empty());
}

TEST(TradeRecordDBTest, FindDayUsesNamedZoneDstBoundaries) {
    const auto config = make_config("find_day_named_zone_dst");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const auto before_day = time_shield::to_timestamp_ms(2026, 3, 28, 22, 30, 0);
    const auto start_day = time_shield::to_timestamp_ms(2026, 3, 28, 23, 30, 0);
    const auto end_day = time_shield::to_timestamp_ms(2026, 3, 29, 21, 30, 0);
    const auto after_day = time_shield::to_timestamp_ms(2026, 3, 29, 22, 30, 0);

    ASSERT_TRUE(db.upsert(make_win_record(1, before_day)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(2, start_day)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(3, end_day)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(4, after_day)).ok());

    const auto result = db.find_day(
        time_shield::to_timestamp_ms(2026, 3, 29, 12, 0, 0),
        optionx::TradeTimeZone::named(time_shield::CET));

    ASSERT_TRUE(result.ok()) << result.message;
    EXPECT_EQ(result.records.size(), 2u);
    EXPECT_FALSE(contains_uid(result.records, 1));
    EXPECT_TRUE(contains_uid(result.records, 2));
    EXPECT_TRUE(contains_uid(result.records, 3));
    EXPECT_FALSE(contains_uid(result.records, 4));
}

TEST(TradeRecordDBTest, FindDayUsesNamedZoneDstEndBoundaries) {
    const auto config = make_config("find_day_named_zone_dst_end");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const auto before_day = time_shield::to_timestamp_ms(2026, 10, 24, 21, 30, 0);
    const auto first_repeated_hour = time_shield::to_timestamp_ms(2026, 10, 25, 0, 30, 0);
    const auto second_repeated_hour = time_shield::to_timestamp_ms(2026, 10, 25, 1, 30, 0);
    const auto late_day = time_shield::to_timestamp_ms(2026, 10, 25, 22, 30, 0);
    const auto after_day = time_shield::to_timestamp_ms(2026, 10, 25, 23, 30, 0);

    ASSERT_TRUE(db.upsert(make_win_record(1, before_day)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(2, first_repeated_hour)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(3, second_repeated_hour)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(4, late_day)).ok());
    ASSERT_TRUE(db.upsert(make_win_record(5, after_day)).ok());

    const auto result = db.find_day(
        time_shield::to_timestamp_ms(2026, 10, 25, 12, 0, 0),
        optionx::TradeTimeZone::named(time_shield::CET));

    ASSERT_TRUE(result.ok()) << result.message;
    EXPECT_EQ(result.records.size(), 3u);
    EXPECT_FALSE(contains_uid(result.records, 1));
    EXPECT_TRUE(contains_uid(result.records, 2));
    EXPECT_TRUE(contains_uid(result.records, 3));
    EXPECT_TRUE(contains_uid(result.records, 4));
    EXPECT_FALSE(contains_uid(result.records, 5));
}

TEST(TradeStatsCalculatorTest, PendingAndErrorFlagsIndependentlyControlPopulation) {
    using State = optionx::TradeState;
    auto a = make_win_record(1, 100000, 10.0, 8.0);
    auto pending = make_win_record(2, 200000, 10.0, 99.0, "GBPUSD", State::IN_PROGRESS);
    auto b = make_win_record(3, 300000, 10.0, 8.0);
    auto error = make_win_record(4, 400000, 10.0, 99.0, "USDJPY", State::CHECK_ERROR);
    for (bool errors : {false, true}) {
        for (bool active : {false, true}) {
            optionx::TradeStatsConfig cfg;
            cfg.include_errors = errors;
            cfg.include_non_terminal = active;
            const auto stats = TradeStatsCalculator::calc({a, pending, b, error}, cfg);
            EXPECT_EQ(stats->total.trades, 2u + errors + active);
            EXPECT_EQ(stats->total.errors, errors ? 1u : 0u);
            EXPECT_DOUBLE_EQ(stats->total.winrate, 1.0);
            EXPECT_DOUBLE_EQ(stats->total.result_rate, 2.0 / (2 + errors + active));
            EXPECT_EQ(stats->by_symbol.count("GBPUSD"), active ? 1u : 0u);
            EXPECT_EQ(stats->by_symbol.count("USDJPY"), errors ? 1u : 0u);
            EXPECT_EQ(stats->series.max_win_series, 2u);
            EXPECT_DOUBLE_EQ(stats->total_profit, 16.0);
            EXPECT_DOUBLE_EQ(stats->total_volume, 20.0);
        }
    }
}

TEST(TradeStatsCalculatorTest, ProfitFactorDistinguishesUnboundedGainFromNoResult) {
    const auto win = make_win_record(1, 100000, 10.0, 7.5);
    const auto loss = make_win_record(2, 200000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS);
    optionx::TradeStatsQuery q;
    q.metrics = {optionx::TradeMetric::PROFIT};
    EXPECT_EQ(TradeStatsCalculator::summarize({win}, q).profit_factor,
              std::numeric_limits<double>::infinity());
    EXPECT_DOUBLE_EQ(TradeStatsCalculator::summarize({}, q).profit_factor, 0.0);
    EXPECT_DOUBLE_EQ(TradeStatsCalculator::summarize({loss}, q).profit_factor, 0.0);
    EXPECT_DOUBLE_EQ(TradeStatsCalculator::summarize({win, loss}, q).profit_factor, 0.75);
}

TEST(TradeStatsCalculatorTest, MixedMoneyRequiresExplicitConversionOfSelectedResults) {
    using Currency = optionx::CurrencyType;
    auto usd = make_win_record(1, 100000, 10.0, 8.0);
    auto eur = make_win_record(2, 200000, 10.0, 8.0);
    eur.currency = Currency::EUR;
    optionx::TradeStatsConfig cfg;
    EXPECT_THROW(TradeStatsCalculator::calc({usd, eur}, cfg), std::invalid_argument);
    optionx::TradeRecordSelection selection;
    selection.filter.trade_currencies = {Currency::EUR};
    EXPECT_DOUBLE_EQ(TradeStatsCalculator::calc({usd, eur}, cfg, selection)->total_profit, 8.0);
    cfg.currency_matrix.base_currency = Currency::USD;
    EXPECT_THROW(TradeStatsCalculator::calc({usd, eur}, cfg), std::invalid_argument);
    for (double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        cfg.currency_matrix.set_rate(Currency::USD, Currency::EUR, invalid);
        EXPECT_THROW(TradeStatsCalculator::calc({usd, eur}, cfg), std::invalid_argument);
    }
    cfg.currency_matrix.set_rate(Currency::USD, Currency::EUR, 0.5);
    const auto stats = TradeStatsCalculator::calc({usd, eur}, cfg);
    EXPECT_DOUBLE_EQ(stats->total_profit, 24.0);
    EXPECT_DOUBLE_EQ(stats->total_volume, 30.0);
    EXPECT_DOUBLE_EQ(stats->total.winrate, 1.0);
    cfg.convert_currency = [](double, Currency, Currency, std::int64_t) {
        return std::numeric_limits<double>::quiet_NaN();
    };
    EXPECT_THROW(TradeStatsCalculator::calc({usd, eur}, cfg), std::invalid_argument);
}

TEST(TradeStatsCalculatorTest, ComputesBasicWinrate) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(3, 3000, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.total.wins, 2u);
    EXPECT_EQ(stats.total.losses, 1u);
    EXPECT_EQ(stats.total.trades, 3u);
    EXPECT_DOUBLE_EQ(stats.total.winrate, 2.0 / 3.0);
    EXPECT_DOUBLE_EQ(stats.total_profit, 6.4);
    EXPECT_DOUBLE_EQ(stats.total_volume, 30.0);
}

TEST(TradeStatsCalculatorTest, ComputesBySymbolAndHour) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 3600000, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 7200000, 10.0, -10.0, "GBPUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.by_symbol.count("EURUSD"), 1u);
    EXPECT_EQ(stats.by_symbol.at("EURUSD").wins, 1u);
    EXPECT_EQ(stats.by_hour[1].wins, 1u);  // 3600000 ms = 1 hour
    EXPECT_EQ(stats.by_hour[2].losses, 1u);
}

TEST(TradeStatsCalculatorTest, NamedZoneUsesDstForLocalHourBuckets) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(
        1,
        time_shield::to_timestamp_ms(2026, 7, 1, 12, 0, 0),
        10.0,
        8.2,
        "EURUSD",
        optionx::TradeState::WIN));

    optionx::TradeStatsConfig named_cfg;
    optionx::TradeRecordSelection named_cfg_selection;
    named_cfg_selection.time_zone = optionx::TradeTimeZone::named(time_shield::CET);
    named_cfg.include_non_terminal = false;
    const auto named_stats = TradeStatsCalculator::calc(records, named_cfg, named_cfg_selection);

    optionx::TradeStatsConfig fixed_cfg;
    optionx::TradeRecordSelection fixed_cfg_selection;
    fixed_cfg_selection.time_zone = optionx::TradeTimeZone::fixed_offset(time_shield::SEC_PER_HOUR);
    fixed_cfg.include_non_terminal = false;
    const auto fixed_stats = TradeStatsCalculator::calc(records, fixed_cfg, fixed_cfg_selection);

    EXPECT_EQ(named_stats->by_hour[14].wins, 1u);
    EXPECT_EQ(named_stats->by_hour[13].wins, 0u);
    EXPECT_EQ(fixed_stats->by_hour[13].wins, 1u);
    EXPECT_EQ(fixed_stats->by_hour[14].wins, 0u);
}

TEST(TradeStatsCalculatorTest, RepeatedDstHourUsesDistinctHourlyProfitBuckets) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(
        1,
        time_shield::to_timestamp_ms(2026, 10, 25, 0, 30, 0),
        10.0,
        8.0,
        "EURUSD",
        optionx::TradeState::WIN));
    records.push_back(make_win_record(
        2,
        time_shield::to_timestamp_ms(2026, 10, 25, 1, 30, 0),
        10.0,
        9.0,
        "EURUSD",
        optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    optionx::TradeRecordSelection cfg_selection;
    cfg_selection.time_zone = optionx::TradeTimeZone::named(time_shield::CET);
    cfg.include_non_terminal = false;
    const auto stats = TradeStatsCalculator::calc(records, cfg, cfg_selection);

    ASSERT_EQ(stats->hourly_profit.x_time.size(), 2u);
    EXPECT_EQ(
        stats->hourly_profit.x_time[0],
        time_shield::to_timestamp_ms(2026, 10, 25, 0, 0, 0));
    EXPECT_EQ(
        stats->hourly_profit.x_time[1],
        time_shield::to_timestamp_ms(2026, 10, 25, 1, 0, 0));
    EXPECT_DOUBLE_EQ(stats->hourly_profit.y_value[0], 8.0);
    EXPECT_DOUBLE_EQ(stats->hourly_profit.y_value[1], 9.0);
}

TEST(TradeStatsCalculatorTest, DrawdownAndEquityCurve) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(3, 3000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 100.0;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.equity_curve.y_value.size(), 3u);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 108.2);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 98.2);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[2], 88.2);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 20.0); // 108.2 - 88.2
    EXPECT_NEAR(stats.max_relative_drawdown, 20.0 / 108.2, 0.001);
}

TEST(TradeStatsCalculatorTest, AsIsInputSortsRealizedCurvesAndSeries) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(3, 3000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, 7.0, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 100.0;
    cfg.include_non_terminal = false;
    cfg.input_order = optionx::TradeStatsInputOrder::AS_IS;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.x_time.size(), 3u);
    EXPECT_EQ(stats.equity_curve.x_time[0], records[1].close_date);
    EXPECT_EQ(stats.equity_curve.x_time[1], records[2].close_date);
    EXPECT_EQ(stats.equity_curve.x_time[2], records[0].close_date);

    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 108.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 115.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[2], 105.0);

    EXPECT_EQ(stats.series.max_win_series, 2u);
    EXPECT_EQ(stats.series.current_series, 1u);
    EXPECT_FALSE(stats.series.current_is_win);
}

TEST(TradeStatsCalculatorTest, PlaceDateAscStillUsesResultTimeForRealizedCurve) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, -100.0, "EURUSD", optionx::TradeState::LOSS));
    records.back().close_date = 5000;
    records.push_back(make_win_record(2, 2000, 10.0, 50.0, "EURUSD", optionx::TradeState::WIN));
    records.back().close_date = 3000;

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 100.0;
    cfg.include_non_terminal = false;
    cfg.input_order = optionx::TradeStatsInputOrder::PLACE_DATE_ASC;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.x_time.size(), 2u);
    EXPECT_EQ(stats.equity_curve.x_time[0], records[1].close_date);
    EXPECT_EQ(stats.equity_curve.x_time[1], records[0].close_date);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 150.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 50.0);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 100.0);
}

TEST(TradeStatsCalculatorTest, SameCloseDateAggregatesRealizedProfitBeforeDrawdown) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, -100.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(2, 2000, 10.0, 100.0, "EURUSD", optionx::TradeState::WIN));
    records[0].close_date = 5000;
    records[1].close_date = 5000;

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 1000.0;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.x_time.size(), 1u);
    EXPECT_EQ(stats.equity_curve.x_time[0], 5000);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 1000.0);
    ASSERT_EQ(stats.profit_curve.y_value.size(), 1u);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[0], 0.0);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 0.0);
}

TEST(TradeStatsCalculatorTest, OutcomeSeriesCountsMultipleRunsInResultTimeOrder) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(8, 8000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(3, 3000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(10, 10000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(4, 4000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(9, 9000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(7, 7000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(6, 6000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(5, 5000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.total.wins, 6u);
    EXPECT_EQ(stats.total.losses, 4u);
    expect_series(stats.series, 3u, 3u, 3u, 2u, 2u, 2u, 3u, true);
}

TEST(TradeStatsCalculatorTest, OutcomeSeriesNeutralResultsBreakRuns) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(3, 3000, 10.0, 0.0, "EURUSD", optionx::TradeState::STANDOFF));
    records.push_back(make_win_record(4, 4000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(5, 5000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(6, 6000, 10.0, 0.0, "EURUSD", optionx::TradeState::REFUND));
    records.push_back(make_win_record(7, 7000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(8, 8000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.total.standoffs, 1u);
    EXPECT_EQ(stats.total.refunds, 1u);
    expect_series(stats.series, 2u, 2u, 2u, 1u, 2u, 2u, 2u, false);

    records.push_back(make_win_record(9, 9000, 10.0, 0.0, "EURUSD", optionx::TradeState::STANDOFF));
    records.push_back(make_win_record(10, 10000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    optionx::TradeStatsQuery q;
    q.metrics = {optionx::TradeMetric::SERIES};
    const auto extended = TradeStatsCalculator::summarize(records, q);
    expect_series(extended.series, 2u, 2u, 2u, 2u, 2.0, 1.5, 1u, false);
}

TEST(TradeStatsCalculatorTest, OutcomeSeriesErrorsBreakRunsOnlyWhenIncluded) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, 0.0, "EURUSD", optionx::TradeState::OPEN_ERROR));
    records.push_back(make_win_record(3, 3000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;

    auto excluded_stats = TradeStatsCalculator::calc(records, cfg);
    expect_series(excluded_stats->series, 2u, 0u, 1u, 0u, 2u, 0u, 2u, true);

    cfg.include_errors = true;
    auto included_stats = TradeStatsCalculator::calc(records, cfg);
    expect_series(included_stats->series, 1u, 0u, 2u, 0u, 1u, 0u, 1u, true);
}

TEST(TradeStatsCalculatorTest, OutcomeSeriesFallsBackToOpenDateWhenCloseDateMissing) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(2, 2000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(3, 3000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    for (auto& record : records) {
        record.close_date = 0;
    }

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);

    expect_series(stats_ptr->series, 1u, 1u, 2u, 1u, 1u, 1u, 1u, true);
}

TEST(TradeStatsCalculatorTest, OutcomeSeriesSelectionFiltersEventStream) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(3, 3000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(4, 4000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records[1].set_last_in_group(true);
    records[3].set_last_in_group(true);

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    optionx::TradeRecordSelection selection;
    selection.filter.only_last_in_group = true;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg, selection);

    expect_series(stats_ptr->series, 1u, 1u, 1u, 1u, 1u, 1u, 1u, true);
}

TEST(TradeStatsCalculatorTest, SameCloseDateSeriesUsesDecisionTimeOrder) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(3, 2000, 10.0, -10.0, "EURUSD", optionx::TradeState::LOSS));
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 3000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    for (auto& record : records) {
        record.close_date = 5000;
    }

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    expect_series(stats.series, 1u, 1u, 2u, 1u, 1u, 1u, 1u, true);
}

TEST(TradeStatsCalculatorTest, SweepLineAggregatesSameTimestampEventsBeforeDrawdown) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 100.0, 10.0, "EURUSD", optionx::TradeState::WIN));
    records.back().open_date = 5000;
    records.back().close_date = 5000;

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 1000.0;
    cfg.balance_mode = optionx::TradeStatsBalanceMode::SWEEP_LINE;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.free_funds_curve.x_time.size(), 1u);
    EXPECT_EQ(stats.free_funds_curve.x_time[0], 5000);
    EXPECT_DOUBLE_EQ(stats.free_funds_curve.y_value[0], 1010.0);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown_free, 0.0);
    EXPECT_DOUBLE_EQ(stats.max_relative_drawdown_free, 0.0);
}

TEST(TradeStatsCalculatorTest, ProfitPercentCurveUsesStartBalance) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 10.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, -5.0, "EURUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 100.0;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.profit_percent_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[0], 10.0);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[1], 5.0);
}

TEST(TradeStatsCalculatorTest, ProfitPercentCurveEmptyWithoutStartBalance) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 10.0, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 0.0;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);

    EXPECT_TRUE(stats_ptr->profit_percent_curve.y_value.empty());
}

TEST(TradeStatsCalculatorTest, RealizedCurveFallsBackToOpenDateWhenCloseDateMissing) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.back().close_date = 0;
    records.push_back(make_win_record(2, 2000, 10.0, 7.0, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    cfg.start_balance = 100.0;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.x_time.size(), 2u);
    EXPECT_EQ(stats.equity_curve.x_time[0], records[0].open_date);
    EXPECT_EQ(stats.equity_curve.x_time[1], records[1].close_date);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 108.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 115.0);
}

TEST(TradeStatsCalculatorTest, RecordBalanceModeUsesSnapshotsWithoutStartBalance) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, -5.0, "EURUSD", optionx::TradeState::LOSS));
    records.back().set_open_balance(1000.0);
    records.back().set_close_balance(995.0);
    records.push_back(make_win_record(2, 2000, 10.0, 15.0, "EURUSD", optionx::TradeState::WIN));
    records.back().set_open_balance(995.0);
    records.back().set_close_balance(1010.0);

    optionx::TradeStatsConfig cfg;
    cfg.equity_mode = optionx::TradeStatsEquityMode::RECORD_BALANCE;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 995.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 1010.0);
    ASSERT_EQ(stats.profit_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[0], -5.0);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[1], 10.0);
    ASSERT_EQ(stats.profit_percent_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[0], -0.5);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[1], 1.0);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 5.0);
}

TEST(TradeStatsCalculatorTest, PortfolioBalanceModeCombinesAccountsInBaseCurrency) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(2, 2000, 1000.0, -900.0, "EURUSD", optionx::TradeState::LOSS));
    records.back().account_id = 2;
    records.back().currency = optionx::CurrencyType::RUB;
    records.back().set_open_balance(90000.0);
    records.back().set_close_balance(89100.0);

    records.push_back(make_win_record(1, 1000, 10.0, 10.0, "EURUSD", optionx::TradeState::WIN));
    records.back().account_id = 1;
    records.back().currency = optionx::CurrencyType::USD;
    records.back().set_open_balance(1000.0);
    records.back().set_close_balance(1010.0);

    optionx::TradeStatsConfig cfg;
    cfg.equity_mode = optionx::TradeStatsEquityMode::PORTFOLIO_BALANCE;
    cfg.currency_matrix.base_currency = optionx::CurrencyType::USD;
    cfg.currency_matrix.set_rate(optionx::CurrencyType::RUB, optionx::CurrencyType::USD, 0.01);
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.x_time.size(), 2u);
    EXPECT_EQ(stats.equity_curve.x_time[0], records[1].close_date);
    EXPECT_EQ(stats.equity_curve.x_time[1], records[0].close_date);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 1010.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 1901.0);

    ASSERT_EQ(stats.profit_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[0], 10.0);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[1], 1.0);
    ASSERT_EQ(stats.profit_percent_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[1], (1.0 / 1900.0) * 100.0);
    EXPECT_DOUBLE_EQ(stats.total_profit, 1.0);
}

TEST(TradeStatsCalculatorTest, RecordBalanceModePreservesZeroCloseBalanceSnapshot) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 100.0, -100.0, "EURUSD", optionx::TradeState::LOSS));
    records.back().set_open_balance(100.0);
    records.back().set_close_balance(0.0);

    optionx::TradeStatsConfig cfg;
    cfg.equity_mode = optionx::TradeStatsEquityMode::RECORD_BALANCE;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.y_value.size(), 1u);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 0.0);
    ASSERT_EQ(stats.profit_curve.y_value.size(), 1u);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[0], -100.0);
    ASSERT_EQ(stats.profit_percent_curve.y_value.size(), 1u);
    EXPECT_DOUBLE_EQ(stats.profit_percent_curve.y_value[0], -100.0);
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 100.0);
    EXPECT_DOUBLE_EQ(stats.max_relative_drawdown, 1.0);
}

TEST(TradeStatsCalculatorTest, PortfolioBalanceModePreservesZeroAccountSnapshot) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 100.0, -100.0, "EURUSD", optionx::TradeState::LOSS));
    records.back().account_id = 1;
    records.back().set_open_balance(100.0);
    records.back().set_close_balance(0.0);

    records.push_back(make_win_record(2, 2000, 10.0, 10.0, "EURUSD", optionx::TradeState::WIN));
    records.back().account_id = 2;
    records.back().set_open_balance(1000.0);
    records.back().set_close_balance(1010.0);

    optionx::TradeStatsConfig cfg;
    cfg.equity_mode = optionx::TradeStatsEquityMode::PORTFOLIO_BALANCE;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg);
    auto& stats = *stats_ptr;

    ASSERT_EQ(stats.equity_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[0], 0.0);
    EXPECT_DOUBLE_EQ(stats.equity_curve.y_value[1], 1010.0);
    ASSERT_EQ(stats.profit_curve.y_value.size(), 2u);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[0], -100.0);
    EXPECT_DOUBLE_EQ(stats.profit_curve.y_value[1], -90.0);
}

TEST(TradeStatsCalculatorTest, SelectionAppliesToMonetaryStats) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.0, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 100.0, 80.0, "EURUSD", optionx::TradeState::WIN));

    optionx::TradeStatsConfig cfg;
    optionx::TradeRecordSelection selection;
    selection.filter.only_first_mm_step = true;
    cfg.include_non_terminal = false;
    auto stats_ptr = TradeStatsCalculator::calc(records, cfg, selection);
    auto& stats = *stats_ptr;

    EXPECT_EQ(stats.total.trades, 1u);
    EXPECT_EQ(stats.total.wins, 1u);
    EXPECT_DOUBLE_EQ(stats.total_volume, 10.0);
    EXPECT_DOUBLE_EQ(stats.total_profit, 8.0);
    EXPECT_DOUBLE_EQ(stats.average_amount, 10.0);
    EXPECT_DOUBLE_EQ(stats.average_profit, 8.0);
    EXPECT_DOUBLE_EQ(stats.average_profit_per_trade, 8.0);
    EXPECT_EQ(stats.by_mm_step.count(0), 1u);
    EXPECT_EQ(stats.by_mm_step.count(1), 0u);
}

TEST(TradeMetaStatsCalculatorTest, CollectsUniqueSymbols) {
    std::vector<TradeRecord> records;
    records.push_back(make_win_record(1, 1000, 10.0, 8.2, "EURUSD", optionx::TradeState::WIN));
    records.push_back(make_win_record(2, 2000, 10.0, -10.0, "GBPUSD", optionx::TradeState::LOSS));

    optionx::TradeStatsConfig cfg;
    cfg.include_non_terminal = false;
    auto meta = TradeMetaStatsCalculator::calc(records, cfg);

    EXPECT_EQ(meta.symbols.size(), 2u);
    EXPECT_EQ(meta.symbol_stats.size(), 2u);
}

namespace {

using Metric = optionx::TradeMetric;
using Axis = optionx::TradeStatsGroup;
using State = optionx::TradeState;
using Currency = optionx::CurrencyType;
using StatsQuery = optionx::TradeStatsQuery;

TEST(TradeStatsQueryTest, OutcomeRatesUseExplicitStatesAndIndependentDenominators) {
    StatsQuery q;
    q.metrics = {Metric::WINRATE};
    q.config.include_non_terminal = true;
    q.config.include_errors = true;
    std::vector<TradeRecord> rows;
    const auto add = [&](State state) {
        const auto id = static_cast<std::int64_t>(rows.size() + 1);
        rows.push_back(make_win_record(id, id * 1000, 10.0, 0.0, "EURUSD", state));
    };
    const auto check = [&](double win, double decisive, double loss, double draw, double result) {
        const auto rates = TradeStatsCalculator::summarize(rows, q).total;
        EXPECT_EQ(rates.trades, rows.size());
        EXPECT_DOUBLE_EQ(rates.winrate, win);
        EXPECT_DOUBLE_EQ(rates.decisive_winrate, decisive);
        EXPECT_DOUBLE_EQ(rates.lossrate, loss);
        EXPECT_DOUBLE_EQ(rates.standoff_rate, draw);
        EXPECT_DOUBLE_EQ(rates.result_rate, result);
        EXPECT_DOUBLE_EQ(rates.winrate + rates.lossrate + rates.standoff_rate,
                         rates.wins + rates.losses + rates.standoffs ? 1.0 : 0.0);
    };
    check(0, 0, 0, 0, 0);
    add(State::REFUND);
    check(0, 0, 0, 0, 1);
    rows.clear();
    add(State::STANDOFF);
    check(0, 0, 0, 1, 1);
    rows.clear();
    for (auto state : {State::UNKNOWN, State::WAITING_OPEN, State::OPEN_SUCCESS,
                       State::IN_PROGRESS, State::WAITING_CLOSE, State::OPEN_ERROR,
                       State::CHECK_ERROR, State::CANCELED_TRADE}) add(state);
    check(0, 0, 0, 0, 0);
    add(State::REFUND);
    add(State::WIN); // Zero profit is not a draw.
    check(1, 1, 0, 0, 0.2);
    rows.clear();
    for (int i = 0; i < 60; ++i) add(State::WIN);
    for (int i = 0; i < 30; ++i) add(State::LOSS);
    for (int i = 0; i < 10; ++i) add(State::STANDOFF);
    check(0.6, 2.0 / 3.0, 0.3, 0.1, 1.0);
}

TEST(TradeStatsQueryTest, WinrateCountsStandoffsButNotOpenTrades) {
    const std::vector<TradeRecord> rows{
        make_win_record(1, 1000, 10.0, 7.5),
        make_win_record(2, 2000, 10.0, -10.0, "EURUSD", State::LOSS),
        make_win_record(3, 3000, 10.0, 0.0, "EURUSD", State::STANDOFF),
        make_win_record(4, 4000, 10.0, 0.0, "EURUSD", State::IN_PROGRESS)
    };
    StatsQuery q;
    q.config.include_non_terminal = true;
    const auto stats = TradeStatsCalculator::summarize(rows, q);
    EXPECT_EQ(stats.total.trades, 4u);
    EXPECT_DOUBLE_EQ(stats.total.winrate, 1.0 / 3.0);
    EXPECT_DOUBLE_EQ(stats.total.decisive_winrate, 0.5);
    EXPECT_DOUBLE_EQ(stats.total.lossrate, 1.0 / 3.0);
    EXPECT_DOUBLE_EQ(stats.total.standoff_rate, 1.0 / 3.0);
    EXPECT_DOUBLE_EQ(stats.total.result_rate, 0.75);
    EXPECT_DOUBLE_EQ(stats.total_profit, -2.5);
}

TEST(TradeStatsQueryTest, DatabaseGroupsAndMetaUseTheSameOutcomeRates) {
    TradeRecordDB db(make_config("stats_rates"));
    std::vector<TradeRecord> rows;
    for (auto state : {State::WIN, State::LOSS, State::STANDOFF, State::REFUND}) {
        for (auto side : {optionx::OrderType::BUY, optionx::OrderType::SELL}) {
            const auto id = static_cast<std::int64_t>(rows.size() + 1);
            auto row = make_win_record(id, 1000 + id, 10.0, 0.0, "EURUSD", state);
            row.order_type = side;
            row.signal_id = 42;
            row.mm_step = 1;
            rows.push_back(row);
        }
    }
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    StatsQuery q;
    q.metrics = {Metric::WINRATE};
    q.group_by = {Axis::SYMBOL, Axis::SIGNAL_NAME, Axis::SIGNAL_ID, Axis::PLATFORM_TYPE,
                  Axis::ACCOUNT_TYPE, Axis::ACCOUNT_ID, Axis::TRADE_CURRENCY, Axis::DURATION,
                  Axis::MM_STEP, Axis::PING, Axis::HOUR, Axis::WEEKDAY, Axis::MONTH_DAY,
                  Axis::MONTH, Axis::SECOND, Axis::MINUTE_OF_DAY, Axis::SECOND_OF_DAY};
    const auto result = db.get_stats(q);
    ASSERT_TRUE(result.ok()) << result.message;
    const auto& s = result.stats;
    const auto check = [](const optionx::TradeWinrateStats& rates) {
        EXPECT_DOUBLE_EQ(rates.winrate, 1.0 / 3.0);
        EXPECT_DOUBLE_EQ(rates.decisive_winrate, 0.5);
        EXPECT_DOUBLE_EQ(rates.lossrate, 1.0 / 3.0);
        EXPECT_DOUBLE_EQ(rates.standoff_rate, 1.0 / 3.0);
        EXPECT_DOUBLE_EQ(rates.result_rate, 1.0);
    };
    EXPECT_EQ(s.buy.trades, 4u);
    EXPECT_EQ(s.sell.trades, 4u);
    const auto& first = rows.front();
    for (const auto* bucket : {&s.total, &s.buy, &s.sell, &s.by_symbol.at(first.symbol),
            &s.by_signal.at(first.signal_name), &s.by_signal_id.at(42), &s.by_platform.at(first.platform_type),
            &s.by_account_type.at(first.account_type), &s.by_account_id.at(first.account_id),
            &s.by_currency.at(first.currency), &s.by_duration.at(first.duration), &s.by_mm_step.at(1),
            &s.ping.by_ping_ms.at(first.ping), &s.by_hour.at(0), &s.by_weekday.at(4),
            &s.by_month_day.at(0), &s.by_month.at(0), &s.by_second.at(1), &s.by_min.at(0),
            &s.by_sec.at(1)}) check(*bucket);
    const auto meta = TradeMetaStatsCalculator::calc(rows);
    check(meta.symbol_stats.at(0).total);
    check(meta.hour_stats.at(0).total);
    check(meta.weekday_stats.at(4).total);
}

TEST(TradeStatsQueryTest, IndependentAxesIgnorePageSizeAndDoNotInflateCounts) {
    TradeRecordDB db(make_config("stats_axes"));
    auto first = make_win_record(1, 3600000, 10.0, 8.0);
    first.signal_id = 44;
    auto second = make_win_record(2, 7200000, 10.0, -10.0, "GBPUSD", State::LOSS);
    second.signal_id = 44;
    second.account_id = 7002;
    second.signal_name = "second";
    second.set_last_in_group(true);
    auto third = make_win_record(3, 10800000, 10.0, 9.0);
    third.signal_id = 45;
    ASSERT_TRUE(db.upsert_batch({first, second, third}).ok());
    TradeRecordQuery page;
    page.selection.filter.signal_ids = {44};
    page.limit = 1;
    page.offset = 1;
    ASSERT_EQ(db.find_records(page).records.size(), 1u);

    StatsQuery q;
    q.selection = page.selection;
    q.group_by = {Axis::SYMBOL, Axis::ACCOUNT_TYPE, Axis::ACCOUNT_ID, Axis::HOUR,
                  Axis::SIGNAL_ID, Axis::SIGNAL_NAME, Axis::HOUR, Axis::SYMBOL};
    const auto result = db.get_stats(q);
    ASSERT_TRUE(result.ok()) << result.message;
    const auto& s = result.stats;
    EXPECT_EQ(s.total.trades, 2u);
    EXPECT_DOUBLE_EQ(s.total.winrate, 0.5);
    EXPECT_DOUBLE_EQ(s.total_profit, -2.0);
    EXPECT_DOUBLE_EQ(s.average_profit, -1.0);
    EXPECT_DOUBLE_EQ(s.total_volume, 20.0);
    EXPECT_EQ(s.by_symbol.size(), 2u);
    EXPECT_EQ(s.by_signal.size(), 2u);
    EXPECT_EQ(s.by_signal_id.size(), 1u);
    EXPECT_EQ(s.by_signal_id.at(44).trades, 2u);
    EXPECT_EQ(s.by_account_type.size(), 1u);
    EXPECT_EQ(s.by_account_id.size(), 2u);
    EXPECT_DOUBLE_EQ(s.by_symbol.at("GBPUSD").total_profit, -10.0);
    EXPECT_EQ(s.by_symbol.at("EURUSD").wins, 1u);
    ASSERT_EQ(s.by_hour.size(), 24u);
    EXPECT_EQ(s.by_hour[1].wins, 1u);
    EXPECT_EQ(s.by_hour[2].losses, 1u);
    EXPECT_TRUE(s.by_sec.empty());
    EXPECT_TRUE(s.by_min.empty());
    EXPECT_TRUE(s.by_platform.empty());
    EXPECT_TRUE(s.equity_curve.x_time.empty());
    EXPECT_TRUE(s.free_funds_curve.x_time.empty());
    EXPECT_TRUE(s.hourly_profit.x_time.empty());
    EXPECT_EQ(s.series.total_win_series, 0u);
    EXPECT_LT(sizeof(optionx::TradeStats), 4096u);

    q.selection.filter.excluded_symbols = {"GBPUSD"};
    const auto one = db.get_stats(q);
    ASSERT_TRUE(one.ok());
    EXPECT_EQ(one.stats.total.trades, 1u);
    EXPECT_DOUBLE_EQ(one.stats.total_profit, 8.0);
    EXPECT_EQ(one.stats.by_symbol.count("GBPUSD"), 0u);

    page.offset = 0;
    page.selection.filter.only_last_in_group = true;
    q.selection = page.selection;
    const auto last = db.find_records(page);
    ASSERT_TRUE(last.ok());
    ASSERT_EQ(last.records.size(), 1u);
    EXPECT_EQ(last.records.front().unique_id, second.unique_id);
    const auto final_group = db.get_stats(q);
    ASSERT_TRUE(final_group.ok());
    EXPECT_EQ(final_group.stats.total.trades, 1u);
    EXPECT_DOUBLE_EQ(final_group.stats.total_profit, -10.0);
}

TEST(TradeStatsQueryTest, EmptyIsNotErrorAndInvalidRequestsReturnNoPartialResults) {
    TradeRecordDB db(make_config("stats_empty"));
    StatsQuery q;
    auto result = db.get_stats(q);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.stats.total.trades, 0u);
    ASSERT_TRUE(db.upsert(make_win_record(1, 123000)).ok());
    q.selection.start_ms = 9;
    q.selection.stop_ms = 4;
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.selection = {};
    q.metrics.clear();
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.metrics = {static_cast<Metric>(255)};
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.metrics = {Metric::WINRATE};
    q.group_by = {static_cast<Axis>(255)};
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.group_by.clear();
    db.shutdown();
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::NOT_OPEN);
}

TEST(TradeStatsQueryTest, CountsAndSeriesDoNotRequireFxButMoneyDoes) {
    TradeRecordDB db(make_config("stats_currency"));
    auto usd = make_win_record(1, 3600000, 10.0, 8.0);
    auto eur = make_win_record(2, 3700000, 10.0, -10.0, "GBPUSD", State::LOSS);
    eur.currency = Currency::EUR;
    ASSERT_TRUE(db.upsert_batch({usd, eur}).ok());
    StatsQuery q;
    q.group_by = {Axis::TRADE_CURRENCY, Axis::SYMBOL};
    const auto failed = db.get_stats(q);
    EXPECT_EQ(failed.status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_FALSE(failed.message.empty());
    EXPECT_EQ(failed.stats.total.trades, 0u);
    EXPECT_TRUE(failed.stats.by_symbol.empty());
    q.metrics = {Metric::WINRATE, Metric::SERIES};
    const auto counts = db.get_stats(q);
    ASSERT_TRUE(counts.ok());
    EXPECT_EQ(counts.stats.by_currency.size(), 2u);
    EXPECT_DOUBLE_EQ(counts.stats.total.winrate, 0.5);
    EXPECT_DOUBLE_EQ(counts.stats.total_profit, 0.0);
    EXPECT_EQ(counts.stats.series.max_loss_series, 1u);
    q.metrics = {Metric::PROFIT};
    q.config.currency_matrix.base_currency = Currency::USD;
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.config.currency_matrix.set_rate(Currency::EUR, Currency::USD, 1.5);
    const auto valued = db.get_stats(q);
    ASSERT_TRUE(valued.ok());
    EXPECT_DOUBLE_EQ(valued.stats.total_profit, -7.0);
    EXPECT_DOUBLE_EQ(valued.stats.by_currency.at(Currency::EUR).total_profit, -15.0);
    EXPECT_DOUBLE_EQ(valued.stats.by_symbol.at("GBPUSD").total_profit, -15.0);
    EXPECT_DOUBLE_EQ(valued.stats.total_volume, 25.0);
    q.config.currency_matrix.set_rate(Currency::EUR, Currency::USD, -1);
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.selection.filter.excluded_trade_currencies = {Currency::EUR};
    EXPECT_DOUBLE_EQ(db.get_stats(q).stats.total_profit, 8.0);
}

TEST(TradeStatsQueryTest, ExternalConversionUsesFrozenRowsOutsideDbLock) {
    TradeRecordDB db(make_config("stats_callback"));
    ASSERT_TRUE(db.upsert(make_win_record(1, 3600000, 10.0, 8.0)).ok());
    StatsQuery q;
    unsigned calls = 0;
    q.config.convert = [&](double value, Currency) {
        if (calls++ == 0) {
            EXPECT_EQ(db.count(), 1u);
            EXPECT_TRUE(db.upsert(make_win_record(2, 7200000)).ok());
        }
        return value * 2;
    };
    q.metrics = {Metric::WINRATE};
    EXPECT_EQ(db.get_stats(q).stats.total.trades, 1u);
    EXPECT_EQ(calls, 0u);
    q.metrics = {Metric::PROFIT};
    const auto converted = db.get_stats(q);
    ASSERT_TRUE(converted.ok()) << converted.message;
    EXPECT_EQ(calls, 2u);
    EXPECT_EQ(db.count(), 2u);
    EXPECT_EQ(converted.stats.total.trades, 1u);
    EXPECT_DOUBLE_EQ(converted.stats.total_profit, 16.0);
    q.config.convert = [](double, Currency) -> double { throw std::runtime_error("No valuation"); };
    EXPECT_FALSE(db.get_stats(q).ok());
    q.config.convert = [](double, Currency) { return std::numeric_limits<double>::quiet_NaN(); };
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
}

TEST(TradeStatsQueryTest, SharedProjectionHonorsExclusionsAndPendingPolicy) {
    TradeRecordDB db(make_config("stats_stale"));
    auto pending = make_win_record(1, 100000, 10.0, 7.0, "EURUSD", State::IN_PROGRESS);
    auto later = make_win_record(2, 765000, 10.0, -10.0, "EURUSD", State::LOSS);
    ASSERT_TRUE(db.upsert_batch({pending, later}).ok());
    StatsQuery q;
    q.selection.filter.excluded_trade_states = {State::LOSS};
    q.config.include_non_terminal = true;
    q.config.include_errors = true;
    auto raw = db.get_stats(q);
    ASSERT_TRUE(raw.ok());
    EXPECT_EQ(raw.stats.total.trades, 1u);
    EXPECT_EQ(raw.stats.total.errors, 0u);
    q.selection.fix_stale_status = true;
    q.selection.filter.trade_states = {State::CHECK_ERROR};
    auto projected = db.get_stats(q);
    ASSERT_TRUE(projected.ok());
    EXPECT_EQ(projected.stats.total.errors, 1u);
    EXPECT_DOUBLE_EQ(projected.stats.total_profit, 0.0);
    const auto standalone = TradeStatsCalculator::summarize({pending, later}, q);
    EXPECT_EQ(standalone.total.errors, projected.stats.total.errors);
    q.config.include_errors = false;
    EXPECT_EQ(db.get_stats(q).stats.total.trades, 0u);
    EXPECT_EQ(db.find_by_uid(1).record.trade_state, State::IN_PROGRESS);
}

TEST(TradeStatsQueryTest, UnboundedCloseAxisAndDstUseSelectedClockWithoutChangingCashTime) {
    TradeRecordDB db(make_config("stats_dst"));
    const auto start = time_shield::to_timestamp_ms(2026, 10, 25, 0, 0, 0);
    auto a = make_win_record(1, start - 3 * 86400000LL, 10.0, 8.0);
    auto b = make_win_record(2, a.place_date + 1000, 10.0, -10.0, "EURUSD", State::LOSS);
    a.close_date = start + 1800000;
    b.close_date = start + 5400000;
    ASSERT_TRUE(db.upsert_batch({a, b}).ok());
    StatsQuery q;
    q.selection.start_ms = start;
    q.selection.stop_ms = start + 7200000;
    q.selection.time_field = TradeRecordTimeField::CLOSE_DATE;
    q.selection.time_zone = optionx::TradeTimeZone::named(time_shield::CET);
    q.selection.filter.hours = {2};
    q.metrics = {Metric::PROFIT, Metric::PROFIT_PERIODS};
    q.group_by = {Axis::HOUR, Axis::WEEKDAY, Axis::MONTH, Axis::MONTH_DAY, Axis::SECOND,
                  Axis::MINUTE_OF_DAY, Axis::SECOND_OF_DAY};
    const auto r = db.get_stats(q);
    ASSERT_TRUE(r.ok()) << r.message;
    EXPECT_EQ(r.stats.total.trades, 2u);
    EXPECT_EQ(r.stats.by_hour.at(2).trades, 2u);
    EXPECT_EQ(r.stats.by_weekday.at(0).trades, 2u);
    EXPECT_EQ(r.stats.by_month_day.at(24).trades, 2u);
    EXPECT_EQ(r.stats.by_month.at(9).trades, 2u);
    EXPECT_EQ(r.stats.by_min.at(150).trades, 2u);
    EXPECT_EQ(r.stats.by_sec.at(9000).trades, 2u);
    EXPECT_EQ(r.stats.by_second.at(0).trades, 2u);
    EXPECT_EQ(r.stats.hourly_profit.x_time, (std::vector<std::int64_t>{start, start + 3600000}));
    EXPECT_EQ(r.stats.hourly_profit.y_value, (std::vector<double>{8.0, -10.0}));
    const auto s = TradeStatsCalculator::summarize({b, a}, q);
    EXPECT_EQ(s.hourly_profit.x_time, r.stats.hourly_profit.x_time);
    EXPECT_DOUBLE_EQ(s.by_hour[2].total_profit, -2.0);
    q.selection.time_field = TradeRecordTimeField::PLACE_DATE;
    EXPECT_EQ(db.get_stats(q).stats.total.trades, 0u);
}

TEST(TradeStatsQueryTest, CoincidentCashFlowsAndOrderedStreaksMatchFullCalculator) {
    TradeRecordDB db(make_config("stats_ties"));
    auto a = make_win_record(1, 1000, 10.0, 8.0);
    auto b = make_win_record(2, 1000, 10.0, -10.0, "GBPUSD", State::LOSS);
    auto c = make_win_record(3, 4000, 10.0, 8.0);
    a.trade_id = 1;
    b.trade_id = (optionx::TradeId{1} << 32) + 2;
    c.trade_id = 3;
    a.close_date = b.close_date = 4000;
    c.close_date = 6000;
    const std::vector<TradeRecord> rows{b, c, a};
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    StatsQuery q;
    q.config.start_balance = 100;
    q.metrics = {Metric::PROFIT, Metric::EQUITY_CURVE, Metric::DRAWDOWN,
                 Metric::FREE_FUNDS, Metric::SERIES};
    q.group_by = {Axis::MM_STEP, Axis::DURATION, Axis::PING, Axis::PLATFORM_TYPE};
    const auto r = db.get_stats(q);
    ASSERT_TRUE(r.ok()) << r.message;
    const auto full = TradeStatsCalculator::calc(rows, q.config, q.selection);
    EXPECT_EQ(r.stats.equity_curve.y_value, (std::vector<double>{98.0, 106.0}));
    EXPECT_EQ(r.stats.free_funds_curve.y_value, (std::vector<double>{80.0, 88.0, 106.0}));
    EXPECT_EQ(r.stats.free_funds_curve.y_value, full->free_funds_curve.y_value);
    EXPECT_EQ(r.stats.profit_curve.y_value, full->profit_curve.y_value);
    EXPECT_DOUBLE_EQ(r.stats.max_absolute_drawdown, 2.0);
    EXPECT_DOUBLE_EQ(r.stats.max_absolute_drawdown_free, 20.0);
    EXPECT_DOUBLE_EQ(r.stats.max_relative_drawdown, full->max_relative_drawdown);
    EXPECT_EQ(r.stats.by_mm_step.at(1).trades, 2u);
    EXPECT_EQ(r.stats.by_duration.at(60).trades, 3u);
    EXPECT_EQ(r.stats.ping.by_ping_ms.at(15).trades, 3u);
    EXPECT_EQ(r.stats.by_platform.at(a.platform_type).trades, 3u);
    expect_series(r.stats.series, 1, 1, 2, 1, 1, 1, 1, true);
    q.metrics = {Metric::DRAWDOWN};
    const auto dd = db.get_stats(q);
    ASSERT_TRUE(dd.ok());
    EXPECT_DOUBLE_EQ(dd.stats.max_absolute_drawdown, 2.0);
    EXPECT_TRUE(dd.stats.equity_curve.x_time.empty());
    EXPECT_TRUE(dd.stats.free_funds_curve.x_time.empty());
    EXPECT_EQ(dd.stats.series.max_win_series, 0u);
}

TEST(TradeStatsQueryTest, CloseOnlyRealizesProfitWithoutInventingStakeRelease) {
    auto trade = make_win_record(1, 1000, 10.0, -10.0, "GBPUSD", State::LOSS);
    trade.open_date = 0;
    StatsQuery q;
    q.config.start_balance = 100;
    q.metrics = {Metric::FREE_FUNDS};
    const auto stats = TradeStatsCalculator::summarize({trade}, q);
    EXPECT_EQ(stats.free_funds_curve.x_time, (std::vector<std::int64_t>{trade.close_date}));
    EXPECT_EQ(stats.free_funds_curve.y_value, (std::vector<double>{90.0}));
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown_free, 10.0);
}

TEST(TradeStatsQueryTest, BalancePresenceAgreesAcrossListDatabaseAndVector) {
    TradeRecordDB db(make_config("stats_balance_presence"));
    auto missing = make_win_record(1, 1000, 10.0, 8.0);
    missing.flags = TradeRecord::FLAG_HAS_OPEN_BALANCE;
    missing.close_balance = 0.0;
    auto zero = make_win_record(2, 2000, 10.0, -10.0, "GBPUSD", State::LOSS);
    zero.set_close_balance(0.0);
    const std::vector<TradeRecord> rows{missing, zero};
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    StatsQuery q;
    const auto check = [&](std::size_t count, double net) {
        TradeRecordQuery page;
        page.selection = q.selection;
        const auto list = db.find_records(page);
        ASSERT_TRUE(list.ok()) << list.message;
        EXPECT_EQ(list.records.size(), count);
        ASSERT_FALSE(list.records.empty());
        EXPECT_EQ(list.records.back().unique_id, zero.unique_id);
        const auto stored = db.get_stats(q);
        ASSERT_TRUE(stored.ok()) << stored.message;
        const auto memory = TradeStatsCalculator::summarize(rows, q);
        EXPECT_EQ(stored.stats.total.trades, count);
        EXPECT_EQ(memory.total.trades, count);
        EXPECT_DOUBLE_EQ(stored.stats.total_profit, net);
        EXPECT_DOUBLE_EQ(memory.total_profit, net);
    };
    check(2, -2.0);
    q.selection.filter.min_balance = 0;
    check(1, -10.0);
    q.selection.filter.max_balance = 0;
    check(1, -10.0);
    q.selection.filter.min_balance.reset();
    check(1, -10.0);
}

TEST(TradeStatsQueryTest, RecordBalanceRejectsMixedAccountsWithoutPartialStatistics) {
    using Mode = optionx::TradeStatsEquityMode;
    TradeRecordDB db(make_config("stats_mixed_balances"));
    const auto a = make_win_record(1, 1000, 10.0, 8.0);
    auto b = make_win_record(2, 2000, 10.0, 8.0);
    b.account_id = a.account_id + 1;
    b.set_open_balance(100.0);
    b.set_close_balance(108.0);
    const std::vector<TradeRecord> rows{a, b};
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    StatsQuery q;
    q.config.equity_mode = Mode::RECORD_BALANCE;
    q.group_by = {Axis::ACCOUNT_ID};
    for (auto metric : {Metric::EQUITY_CURVE, Metric::DRAWDOWN}) {
        q.metrics = {metric};
        const auto rejected = db.get_stats(q);
        EXPECT_EQ(rejected.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        EXPECT_NE(rejected.message.find("PORTFOLIO_BALANCE"), std::string::npos);
        EXPECT_EQ(rejected.stats.total.trades, 0u);
        EXPECT_TRUE(rejected.stats.by_account_id.empty());
        EXPECT_TRUE(rejected.stats.equity_curve.y_value.empty());
        EXPECT_DOUBLE_EQ(rejected.stats.max_absolute_drawdown, 0.0);
        EXPECT_THROW(TradeStatsCalculator::summarize(rows, q), std::invalid_argument);
    }
    EXPECT_THROW(TradeStatsCalculator::calc(rows, q.config), std::invalid_argument);
    EXPECT_THROW(TradeMetaStatsCalculator::calc(rows, q.config), std::invalid_argument);
    q.metrics = {Metric::WINRATE, Metric::PROFIT};
    const auto counts = db.get_stats(q);
    ASSERT_TRUE(counts.ok()) << counts.message;
    EXPECT_DOUBLE_EQ(counts.stats.total.winrate, 1.0);
    EXPECT_DOUBLE_EQ(counts.stats.total_profit, 16.0);
    q.metrics = {Metric::PROFIT, Metric::EQUITY_CURVE, Metric::DRAWDOWN};
    EXPECT_EQ(db.get_stats(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.selection.filter.account_ids = {a.account_id};
    const auto single = db.get_stats(q);
    ASSERT_TRUE(single.ok()) << single.message;
    EXPECT_EQ(single.stats.equity_curve.y_value, (std::vector<double>{1008.0}));
    q.selection.filter.account_ids.clear();
    q.config.equity_mode = Mode::PORTFOLIO_BALANCE;
    const auto portfolio = db.get_stats(q);
    ASSERT_TRUE(portfolio.ok()) << portfolio.message;
    EXPECT_DOUBLE_EQ(portfolio.stats.total_profit, 16.0);
    EXPECT_DOUBLE_EQ(portfolio.stats.max_absolute_drawdown, 0.0);
    EXPECT_EQ(portfolio.stats.equity_curve.y_value, (std::vector<double>{1008.0, 1116.0}));
    q.config.equity_mode = Mode::SYNTHETIC_PROFIT;
    q.config.start_balance = 1100.0;
    const auto synthetic = db.get_stats(q);
    ASSERT_TRUE(synthetic.ok()) << synthetic.message;
    EXPECT_DOUBLE_EQ(synthetic.stats.total_profit, 16.0);
    EXPECT_DOUBLE_EQ(synthetic.stats.max_absolute_drawdown, 0.0);
    EXPECT_EQ(synthetic.stats.equity_curve.y_value, (std::vector<double>{1108.0, 1116.0}));
}

TEST(TradeStatsQueryTest, RecordBalanceChecksFullKeyOnlyForContributingSnapshots) {
    const auto a = make_win_record(1, 1000);
    const auto b = make_win_record(2, 1000);
    StatsQuery q;
    q.config.equity_mode = optionx::TradeStatsEquityMode::RECORD_BALANCE;
    q.config.currency_matrix.base_currency = Currency::USD;
    q.config.currency_matrix.set_rate(Currency::EUR, Currency::USD, 1.5);
    q.metrics = {Metric::DRAWDOWN};
    auto other = b;
    other.platform_type = optionx::PlatformType::SIMULATOR;
    EXPECT_THROW(TradeStatsCalculator::summarize({a, other}, q), std::invalid_argument);
    other = b;
    other.account_type = optionx::AccountType::REAL;
    EXPECT_THROW(TradeStatsCalculator::summarize({a, other}, q), std::invalid_argument);
    other = b;
    other.currency = Currency::EUR;
    EXPECT_THROW(TradeStatsCalculator::summarize({a, other}, q), std::invalid_argument);
    other = b;
    ++other.account_id;
    other.set_close_balance(0.0);
    EXPECT_THROW(TradeStatsCalculator::summarize({a, other}, q), std::invalid_argument);
    other.flags = TradeRecord::FLAG_HAS_OPEN_BALANCE;
    EXPECT_NO_THROW(TradeStatsCalculator::summarize({a, other}, q));
    other.set_close_balance(0.0);
    other.trade_state = State::IN_PROGRESS;
    q.config.include_non_terminal = true;
    EXPECT_NO_THROW(TradeStatsCalculator::summarize({other, a}, q));
}

TEST(TradeStatsQueryTest, WeeklyPlacementAndCloseSelectionsDifferAtMondayBoundary) {
    TradeRecordDB db(make_config("stats_week_axis"));
    constexpr std::int64_t monday = 1704067200000LL; // 2024-01-01 00:00 UTC
    const auto crossed = make_win_record(1, monday - 30000, 10.0, 8.0);
    ASSERT_TRUE(db.upsert(crossed).ok());
    StatsQuery q;
    q.selection.start_ms = monday;
    q.selection.stop_ms = monday + 7LL * 86400000;
    for (auto axis : {TradeRecordTimeField::AUTO, TradeRecordTimeField::PLACE_DATE,
                      TradeRecordTimeField::CLOSE_DATE}) {
        q.selection.time_field = axis;
        const auto result = db.get_stats(q);
        ASSERT_TRUE(result.ok()) << result.message;
        const bool closed = axis == TradeRecordTimeField::CLOSE_DATE;
        EXPECT_EQ(result.stats.total.trades, closed ? 1u : 0u);
        EXPECT_DOUBLE_EQ(result.stats.total_profit, closed ? 8.0 : 0.0);
    }
}

TEST(TradeStatsQueryTest, StreakAveragesRetainFractionalLengthsOnBothSides) {
    StatsQuery q;
    q.metrics = {Metric::SERIES};
    for (auto majority : {State::WIN, State::LOSS}) {
        const auto minority = majority == State::WIN ? State::LOSS : State::WIN;
        std::vector<TradeRecord> rows;
        for (auto state : {majority, minority, majority, majority}) {
            const auto id = static_cast<std::int64_t>(rows.size()) + 1;
            rows.push_back(make_win_record(id, id * 1000, 10.0, state == State::WIN ? 8.0 : -10.0,
                                           "EURUSD", state));
        }
        const auto stats = TradeStatsCalculator::summarize(rows, q);
        const bool wins = majority == State::WIN;
        const auto runs = wins ? stats.series.total_win_series : stats.series.total_loss_series;
        ASSERT_EQ(runs, 2u);
        EXPECT_DOUBLE_EQ(stats.series.avg_win_series, wins ? 1.5 : 1.0);
        EXPECT_DOUBLE_EQ(stats.series.avg_loss_series, wins ? 1.0 : 1.5);
    }
}

TEST(TradeStatsQueryTest, AbsentStreaksHaveZeroMean) {
    StatsQuery q;
    q.metrics = {Metric::SERIES};
    const auto empty = TradeStatsCalculator::summarize({}, q);
    EXPECT_DOUBLE_EQ(empty.series.avg_win_series, 0.0);
    EXPECT_DOUBLE_EQ(empty.series.avg_loss_series, 0.0);
    for (auto state : {State::WIN, State::LOSS}) {
        const bool wins = state == State::WIN;
        const auto row = make_win_record(1, 1000, 10.0, wins ? 8.0 : -10.0, "EURUSD", state);
        const auto stats = TradeStatsCalculator::summarize({row}, q);
        EXPECT_DOUBLE_EQ(stats.series.avg_win_series, wins ? 1.0 : 0.0);
        EXPECT_DOUBLE_EQ(stats.series.avg_loss_series, wins ? 0.0 : 1.0);
    }
}

TEST(TradeStatsQueryTest, BalanceTiesUseDecisionThenFullIdNotCursorOrInputOrder) {
    TradeRecordDB db(make_config("stats_balance_ties"));
    auto a = make_win_record(1, 1000, 10.0, 8.0);
    auto b = make_win_record(2, 1000, 10.0, -10.0, "GBPUSD", State::LOSS);
    a.trade_id = 2;
    b.trade_id = (optionx::TradeId{1} << 32) + 1;
    b.set_close_balance(998.0);
    ASSERT_TRUE(db.upsert_batch({a, b}).ok());
    StatsQuery q;
    q.metrics = {Metric::EQUITY_CURVE, Metric::DRAWDOWN};
    for (auto mode : {optionx::TradeStatsEquityMode::RECORD_BALANCE,
                      optionx::TradeStatsEquityMode::PORTFOLIO_BALANCE}) {
        q.config.equity_mode = mode;
        const auto snapshot = db.get_stats(q);
        ASSERT_TRUE(snapshot.ok()) << snapshot.message;
        const auto standalone = TradeStatsCalculator::summarize({b, a}, q);
        EXPECT_EQ(snapshot.stats.equity_curve.y_value, (std::vector<double>{998.0}));
        EXPECT_EQ(standalone.equity_curve.y_value, snapshot.stats.equity_curve.y_value);
        EXPECT_DOUBLE_EQ(snapshot.stats.max_absolute_drawdown, 2.0);
        auto later = a;
        later.place_date += 1;
        const auto reordered = TradeStatsCalculator::summarize({later, b}, q);
        EXPECT_EQ(reordered.equity_curve.y_value, (std::vector<double>{1008.0}));
    }
}

TEST(TradeStatsQueryTest, SimultaneousPortfolioLossIncludesBothInitialBalances) {
    auto a = make_win_record(1, 1000, 10.0, -10.0, "GBPUSD", State::LOSS);
    auto b = make_win_record(2, 1000, 10.0, -10.0, "EURUSD", State::LOSS);
    b.account_id = a.account_id + 1;
    StatsQuery q;
    q.metrics = {Metric::EQUITY_CURVE, Metric::DRAWDOWN};
    q.config.equity_mode = optionx::TradeStatsEquityMode::PORTFOLIO_BALANCE;
    const auto stats = TradeStatsCalculator::summarize({a, b}, q);
    EXPECT_EQ(stats.equity_curve.y_value, (std::vector<double>{1980.0}));
    EXPECT_DOUBLE_EQ(stats.max_absolute_drawdown, 20.0);
    EXPECT_DOUBLE_EQ(stats.max_relative_drawdown, 0.01);
}

TEST(TradeStatsQueryTest, PortfolioAndMetaMatchWithoutReplacingBaseFilters) {
    TradeRecordDB db(make_config("stats_portfolio"));
    auto usd = make_win_record(1, 1000, 10.0, 10.0);
    auto rub = make_win_record(2, 2000, 1000.0, -900.0, "GBPUSD", State::LOSS);
    rub.account_id = 2;
    rub.currency = Currency::RUB;
    rub.set_open_balance(90000);
    rub.set_close_balance(89100);
    auto ignored = make_win_record(3, 3600001);
    const std::vector<TradeRecord> rows{usd, rub, ignored};
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    StatsQuery q;
    q.selection.filter.hours = {0};
    q.config.equity_mode = optionx::TradeStatsEquityMode::PORTFOLIO_BALANCE;
    q.config.currency_matrix.base_currency = Currency::USD;
    q.config.currency_matrix.set_rate(Currency::RUB, Currency::USD, 0.01);
    q.metrics = {Metric::PROFIT, Metric::EQUITY_CURVE, Metric::DRAWDOWN};
    q.group_by = {Axis::SYMBOL, Axis::TRADE_CURRENCY, Axis::HOUR};
    const auto result = db.get_stats(q);
    ASSERT_TRUE(result.ok()) << result.message;
    EXPECT_DOUBLE_EQ(result.stats.total_profit, 1.0);
    EXPECT_EQ(result.stats.equity_curve.y_value, (std::vector<double>{1010, 1901}));
    EXPECT_DOUBLE_EQ(result.stats.max_absolute_drawdown, 9.0);
    EXPECT_DOUBLE_EQ(result.stats.max_relative_drawdown, 9.0 / 1910.0);
    const auto meta = TradeMetaStatsCalculator::calc(rows, q.config, q.selection);
    EXPECT_EQ(meta.hour_stats[1].total.trades, 0u);
    EXPECT_DOUBLE_EQ(meta.hour_stats[0].total_profit, result.stats.by_hour.at(0).total_profit);
    ASSERT_EQ(meta.symbols.size(), 2u);
    for (std::size_t i = 0; i < meta.symbols.size(); ++i) {
        const auto& bucket = result.stats.by_symbol.at(meta.symbols[i]);
        EXPECT_EQ(meta.symbol_stats[i].total.trades, bucket.trades);
        EXPECT_DOUBLE_EQ(meta.symbol_stats[i].total_profit, bucket.total_profit);
    }
    q.config.equity_mode = optionx::TradeStatsEquityMode::RECORD_BALANCE;
    q.selection.filter.account_ids = {usd.account_id};
    EXPECT_EQ(db.get_stats(q).stats.equity_curve.y_value, (std::vector<double>{1010}));
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
