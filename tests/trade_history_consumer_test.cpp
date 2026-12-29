/// \file trade_history_consumer_test.cpp
/// \brief C++17 DTO consumer without a database or platform include.

#include <optionx_cpp/data/trading.hpp>

int main() {
    using namespace optionx;
    static_assert(sizeof(TradeId) == 8);
    TradeRecordQuery page;
    page.selection.start_ms = 1704067200000LL;
    page.selection.stop_ms = page.selection.start_ms + 7LL * 86400000;
    page.selection.filter.symbols = {"EURUSD", "GBPUSD"};
    page.selection.filter.excluded_symbols = {"GBPUSD"};
    page.selection.filter.trade_currencies = {CurrencyType::USD};
    page.limit = 20;

    TradeStatsQuery query;
    query.selection = page.selection;
    query.metrics = {TradeMetric::WINRATE};
    query.group_by = {TradeStatsGroup::SYMBOL, TradeStatsGroup::SIGNAL_NAME};
    if (!query.valid() || query.needs_valuation()) return 1;
    if (query.selection.resolved_range_mode() != TimeRangeMode::HALF_OPEN) return 2;
    page.selection.filter.symbols.clear();
    return query.selection.filter.symbols.size() == 2 ? 0 : 3;
}
