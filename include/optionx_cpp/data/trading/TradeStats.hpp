#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_STATS_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_STATS_HPP_INCLUDED

/// \file TradeStats.hpp
/// \brief DTOs for trade statistics, charting, and meta-analysis.

#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "enums.hpp"
#include "TradeRecord.hpp"
#include "TradeRecordSelection.hpp"
#include "trade_state_traits.hpp"

namespace optionx {

    /// \class TradeWinrateStats
    /// \brief Aggregated counts for win/loss/standoff/refund/error outcomes.
    class TradeWinrateStats {
    public:
        std::uint64_t wins = 0;
        std::uint64_t losses = 0;
        std::uint64_t standoffs = 0;
        std::uint64_t refunds = 0;
        std::uint64_t errors = 0;
        std::uint64_t trades = 0;

        double winrate = 0.0;       ///< wins / (wins + losses + standoffs).
        double result_rate = 0.0;   ///< (wins + losses + standoffs + refunds) / trades.
        double total_profit = 0.0;  ///< Valued result P&L when PROFIT is requested.
        double decisive_winrate = 0.0; ///< wins / (wins + losses), excluding draws.
        double lossrate = 0.0;         ///< losses / (wins + losses + standoffs).
        double standoff_rate = 0.0;    ///< standoffs / (wins + losses + standoffs).

        /// \brief Counts one selected row. Pending rows have no outcome yet.
        void add(const TradeRecord& record, double profit = 0.0) {
            ++trades;
            total_profit += profit;
            if (record.trade_state == TradeState::WIN) {
                ++wins;
            } else if (record.trade_state == TradeState::LOSS) {
                ++losses;
            } else if (record.trade_state == TradeState::STANDOFF) {
                ++standoffs;
            } else if (record.trade_state == TradeState::REFUND) {
                ++refunds;
            } else if (is_error_trade_state(record.trade_state)) {
                ++errors;
            }
        }

        /// \brief Recalculates rates after all adds. An empty denominator gives zero.
        void calc() noexcept {
            const auto decisive = wins + losses;
            const auto settled = decisive + standoffs;
            const auto ratio = [](std::uint64_t count, std::uint64_t total) noexcept {
                return total ? static_cast<double>(count) / static_cast<double>(total) : 0.0;
            };
            winrate = ratio(wins, settled);
            decisive_winrate = ratio(wins, decisive);
            lossrate = ratio(losses, settled);
            standoff_rate = ratio(standoffs, settled);
            result_rate = ratio(settled + refunds, trades);
        }
    };

    /// \class TradeChartData
    /// \brief Simple x/y chart series with optional string labels.
    class TradeChartData {
    public:
        std::vector<std::int64_t> x_time;   ///< X-axis timestamps in milliseconds.
        std::vector<double>       y_value;  ///< Y-axis numeric values.
        std::vector<std::string>  x_label;  ///< Optional human-readable X labels.
    };

    /// \struct TradeSeriesStats
    /// \brief Win/loss streak statistics.
    struct TradeSeriesStats {
        std::uint64_t max_win_series = 0;
        std::uint64_t max_loss_series = 0;
        double avg_win_series = 0.0;  ///< Mean winning run length, zero when there are no wins.
        double avg_loss_series = 0.0; ///< Mean losing run length, zero when there are no losses.
        std::uint64_t total_win_series = 0;
        std::uint64_t total_loss_series = 0;
        std::uint64_t current_series = 0;
        bool current_is_win = false;
    };

    /// \struct TradePingStats
    /// \brief Result distribution grouped by ping bucket.
    struct TradePingStats {
        std::map<std::int64_t, TradeWinrateStats> by_ping_ms; ///< Key = ping rounded to ms.
    };

    /// \class TradeStats
    /// \brief Trade report. Unrequested dimensions and curves remain empty.
    /// \details The full standalone calculator fills all calendar vectors.
    /// With a query, request the matching group before indexing a vector.
    class TradeStats {
    public:
        TradeWinrateStats total;
        TradeWinrateStats buy;
        TradeWinrateStats sell;

        std::map<std::string, TradeWinrateStats>  by_symbol;
        std::map<std::string, TradeWinrateStats>  by_signal;
        std::map<SignalId, TradeWinrateStats> by_signal_id;
        std::map<PlatformType, TradeWinrateStats> by_platform;
        std::map<AccountType, TradeWinrateStats> by_account_type;
        std::map<std::int64_t, TradeWinrateStats> by_account_id;
        std::map<CurrencyType, TradeWinrateStats> by_currency;
        std::map<std::uint32_t, TradeWinrateStats> by_duration;
        std::map<std::int32_t, TradeWinrateStats> by_mm_step;

        std::vector<TradeWinrateStats> by_sec; ///< Index = second of day (0..86399).
        std::vector<TradeWinrateStats> by_min; ///< Index = minute of day (0..1439).
        std::vector<TradeWinrateStats> by_hour; ///< Index = hour (0..23).
        std::vector<TradeWinrateStats> by_weekday; ///< Index = weekday (0=Sun..6=Sat).
        std::vector<TradeWinrateStats> by_month_day; ///< Index = day of month (0..30).
        std::vector<TradeWinrateStats> by_month; ///< Index = month (0..11, 0=Jan).
        std::vector<TradeWinrateStats> by_second; ///< Index = second (0..59).

        double total_volume = 0.0;            ///< Sum of all trade amounts.
        double total_profit = 0.0;            ///< Sum of net PnL across result-state trades.
        double gross_profit = 0.0;            ///< Sum of positive profits.
        double gross_loss = 0.0;              ///< Sum of negative profits (absolute).
        double profit_factor = 0.0;           ///< Gross profit / gross loss. With no loss, +infinity for a gain and 0 otherwise.

        double average_amount = 0.0;          ///< total_volume / selected monetary result trades count.
        double average_profit = 0.0;          ///< total_profit / selected monetary result trades count.
        double average_profit_per_trade = 0.0; ///< Alias-style per-trade average over selected monetary result trades.

        double max_profit_trade = 0.0;
        double max_loss_trade = 0.0;

        double max_absolute_drawdown = 0.0;
        double max_relative_drawdown = 0.0;
        std::int64_t max_drawdown_date = 0;

        double max_absolute_drawdown_free = 0.0;
        double max_relative_drawdown_free = 0.0;
        std::int64_t max_drawdown_date_free = 0;

        TradeChartData equity_curve;
        TradeChartData free_funds_curve;
        TradeChartData profit_curve;
        TradeChartData profit_percent_curve; ///< Cumulative net PnL as percent of start_balance when start_balance > 0.
        TradeChartData daily_profit;
        TradeChartData hourly_profit;

        TradeSeriesStats series;
        TradePingStats ping;
    };

    /// \enum TradeStatsBalanceMode
    /// \brief Controls optional free-funds curve computation.
    enum class TradeStatsBalanceMode {
        SIMPLE,     ///< Do not build an event-driven free-funds curve.
        SWEEP_LINE  ///< Build free funds from open/close cash-lock events.
    };

    /// \enum TradeStatsEquityMode
    /// \brief Selects the source used for equity/profit/drawdown curves.
    enum class TradeStatsEquityMode {
        SYNTHETIC_PROFIT, ///< start_balance plus cumulative realized profit.
        RECORD_BALANCE,   ///< Single-account curve from TradeRecord close balance snapshots.
        PORTFOLIO_BALANCE ///< Multi-account curve from per-account balance snapshots.
    };

    /// \class TradeCurrencyConversionMatrix
    /// \brief Static currency conversion rates for portfolio statistics.
    class TradeCurrencyConversionMatrix {
    public:
        CurrencyType base_currency = CurrencyType::UNKNOWN; ///< Reporting currency for converted values.
        std::map<std::pair<CurrencyType, CurrencyType>, double> rates; ///< Pair(from, to) -> multiplier.

        /// \brief Sets a direct conversion multiplier.
        void set_rate(CurrencyType from, CurrencyType to, double rate) {
            rates[{from, to}] = rate;
        }

        /// \brief Converts a value between currencies, using inverse rates when possible.
        /// \throws std::invalid_argument If conversion is requested without a valid rate.
        double convert(double value, CurrencyType from, CurrencyType to) const {
            if (from == to || to == CurrencyType::UNKNOWN) return value;
            if (from == CurrencyType::UNKNOWN) {
                throw std::invalid_argument("Unknown trade currency");
            }

            const auto direct = rates.find({from, to});
            const auto rate = direct != rates.end() ? direct : rates.find({to, from});
            if (rate == rates.end() || !std::isfinite(rate->second) || rate->second <= 0.0) {
                throw std::invalid_argument("Missing or invalid trade currency conversion rate");
            }
            return direct != rates.end() ? value * rate->second : value / rate->second;
        }

        /// \brief Converts a value to base_currency when it is configured.
        double convert_to_base(double value, CurrencyType from) const {
            return convert(value, from, base_currency);
        }
    };

    /// \enum TradeStatsInputOrder
    /// \brief Legacy hint about the order of input records.
    /// \details Statistics calculators do not trust input order for realized
    /// curves or win/loss series. Monetary curves aggregate timestamped
    /// events; win/loss series are ordered by result timestamp with a
    /// decision-time tie breaker.
    enum class TradeStatsInputOrder {
        AS_IS,           ///< Records may be in any order; statistics order relevant streams internally.
        PLACE_DATE_ASC   ///< Deprecated hint; realized statistics are still ordered by result timestamp.
    };

    /// \class TradeStatsConfig
    /// \brief Configuration controlling which trades are counted and how.
    class TradeStatsConfig {
    public:
        double start_balance = 0.0;
        bool include_errors = false; ///< Include errors in counts and as breaks in terminal streaks.
        bool include_non_terminal = false; ///< Count pending rows, never invent a result or cash flow.
        std::function<double(double value, CurrencyType from)> convert; ///< Optional currency converter.
        std::function<double(double value, CurrencyType from, CurrencyType to, std::int64_t timestamp_ms)>
            convert_currency; ///< Optional timestamp-aware converter.
        TradeCurrencyConversionMatrix currency_matrix; ///< Static rates for multi-currency statistics.
        TradeStatsEquityMode equity_mode = TradeStatsEquityMode::SYNTHETIC_PROFIT;
        TradeStatsBalanceMode balance_mode = TradeStatsBalanceMode::SWEEP_LINE;
        TradeStatsInputOrder input_order = TradeStatsInputOrder::AS_IS;
    };

    /// \enum TradeMetric
    /// \brief Expensive outputs are opt-in. Outcome counts always accompany a result.
    enum class TradeMetric {
        WINRATE, PROFIT, DRAWDOWN, EQUITY_CURVE, FREE_FUNDS, SERIES, PROFIT_PERIODS
    };

    /// \enum TradeStatsGroup
    /// \brief Independent dimensions, not a Cartesian product.
    enum class TradeStatsGroup {
        SYMBOL, SIGNAL_NAME, SIGNAL_ID, PLATFORM_TYPE, ACCOUNT_TYPE, ACCOUNT_ID,
        TRADE_CURRENCY, DURATION, MM_STEP, PING,
        HOUR, WEEKDAY, MONTH_DAY, MONTH, SECOND, MINUTE_OF_DAY, SECOND_OF_DAY
    };

    /// \struct TradeStatsQuery
    /// \brief One selection shared with list queries. No offset or limit applies.
    struct TradeStatsQuery {
        TradeRecordSelection selection;
        TradeStatsConfig config;
        std::vector<TradeMetric> metrics = {TradeMetric::WINRATE, TradeMetric::PROFIT};
        std::vector<TradeStatsGroup> group_by;

        /// \brief True if the requested calculation uses any monetary values.
        bool needs_valuation() const noexcept {
            for (const auto metric : metrics) {
                if (metric != TradeMetric::WINRATE && metric != TradeMetric::SERIES) return true;
            }
            return false;
        }

        /// \brief Validate the request before opening a history cursor.
        bool valid() const noexcept {
            if (!selection.valid() || metrics.empty()) return false;
            for (const auto metric : metrics) {
                if (metric < TradeMetric::WINRATE || metric > TradeMetric::PROFIT_PERIODS) return false;
            }
            for (const auto group : group_by) {
                if (group < TradeStatsGroup::SYMBOL || group > TradeStatsGroup::SECOND_OF_DAY) return false;
            }
            return config.equity_mode >= TradeStatsEquityMode::SYNTHETIC_PROFIT &&
                   config.equity_mode <= TradeStatsEquityMode::PORTFOLIO_BALANCE &&
                   config.balance_mode >= TradeStatsBalanceMode::SIMPLE &&
                   config.balance_mode <= TradeStatsBalanceMode::SWEEP_LINE &&
                   (!needs_valuation() || std::isfinite(config.start_balance));
        }
    };

    /// \class TradeMetaStats
    /// \brief Meta-analysis: available values and per-value statistics.
    class TradeMetaStats {
    public:
        std::vector<PlatformType> platforms;
        std::vector<AccountType> accounts;
        std::vector<CurrencyType> currencies;
        std::vector<std::string> symbols;
        std::vector<std::string> signals;
        std::vector<std::uint32_t> durations;
        bool has_demo = false;
        bool has_real = false;

        std::vector<TradeStats> platform_stats;
        std::vector<TradeStats> account_stats;
        std::vector<TradeStats> currency_stats;
        std::vector<TradeStats> signal_stats;
        std::vector<TradeStats> symbol_stats;
        std::vector<TradeStats> duration_stats;
        std::vector<TradeStats> hour_stats;
        std::vector<TradeStats> weekday_stats;
    };

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_STATS_HPP_INCLUDED
