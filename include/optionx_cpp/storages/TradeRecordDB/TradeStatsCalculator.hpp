#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_HPP_INCLUDED

/// \file TradeStatsCalculator.hpp
/// \brief Computes TradeStats from a vector of TradeRecord objects.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include <time_shield.hpp>

#include <optionx_cpp/data/trading.hpp>
#include "TradeRecordFilterMatcher.hpp"
#include "TradeRecordStatusFixer.hpp"

namespace optionx::storage {

    namespace detail {
        inline bool selected_for_stats(const TradeRecord& rec, const TradeStatsConfig& config) noexcept {
            if (!config.include_errors && is_error_trade_state(rec.trade_state)) return false;
            return config.include_non_terminal || is_terminal_trade_state(rec.trade_state);
        }
    }

    /// \class TradeStatsCalculator
    /// \brief Static calculator producing a full statistical summary over trade records.
    class TradeStatsCalculator {
    public:
        /// \brief Complete standalone report. Pass a selection as the third argument.
        /// \throws std::invalid_argument For invalid requests or missing valuation.
        static std::unique_ptr<TradeStats> calc(
                const std::vector<TradeRecord>& records,
                const TradeStatsConfig& config = {},
                const TradeRecordSelection& selection = {}) {
            return std::make_unique<TradeStats>(summarize(records, full_query(config, selection)));
        }

        /// \brief Apply the same query to an in-memory vector without a database.
        static TradeStats summarize(const std::vector<TradeRecord>& records, const TradeStatsQuery& query) {
            if (!query.valid()) throw std::invalid_argument("Invalid statistics query");
            return calculate(query, [&](auto&& accept) {
                for_each_selected(records, query.selection, accept);
            });
        }

    private:
        friend class TradeRecordDB;
        friend class TradeMetaStatsCalculator;

        static TradeStatsQuery full_query(
                const TradeStatsConfig& config, const TradeRecordSelection& selection) {
            using M = TradeMetric;
            using G = TradeStatsGroup;
            TradeStatsQuery query;
            query.selection = selection;
            query.config = config;
            query.metrics = {M::WINRATE, M::PROFIT, M::DRAWDOWN, M::EQUITY_CURVE,
                             M::FREE_FUNDS, M::SERIES, M::PROFIT_PERIODS};
            query.group_by = {G::SYMBOL, G::SIGNAL_NAME, G::SIGNAL_ID, G::PLATFORM_TYPE,
                              G::ACCOUNT_TYPE, G::ACCOUNT_ID, G::TRADE_CURRENCY, G::DURATION,
                              G::MM_STEP, G::PING, G::HOUR, G::WEEKDAY, G::MONTH_DAY, G::MONTH,
                              G::SECOND, G::MINUTE_OF_DAY, G::SECOND_OF_DAY};
            return query;
        }

        template<class Visit>
        static void for_each_selected(
                const std::vector<TradeRecord>& records,
                const TradeRecordSelection& selection,
                Visit&& visit) {
            std::int64_t latest = 0;
            if (selection.fix_stale_status) {
                const auto population = TradeRecordStatusFixer::population(selection);
                for (const auto& rec : records) {
                    if (is_terminal_trade_state(rec.trade_state) && rec.close_date > latest &&
                        TradeRecordFilterMatcher::match(rec, population)) latest = rec.close_date;
                }
            }
            const auto border = TradeRecordStatusFixer::border(selection, latest);
            for (const auto& rec : records) {
                if (TradeRecordStatusFixer::is_stale(rec, border)) {
                    auto copy = rec;
                    copy.trade_state = TradeState::CHECK_ERROR;
                    if (TradeRecordFilterMatcher::match(copy, selection)) visit(copy);
                } else if (TradeRecordFilterMatcher::match(rec, selection)) {
                    visit(rec);
                }
            }
        }

        template<class Enumerate>
        static TradeStats calculate(const TradeStatsQuery& query, Enumerate&& enumerate);

        struct AccountKey {
            optionx::PlatformType platform_type = optionx::PlatformType::UNKNOWN;
            optionx::AccountType account_type = optionx::AccountType::UNKNOWN;
            std::int64_t account_id = 0;
            optionx::CurrencyType currency = optionx::CurrencyType::UNKNOWN;

            bool operator<(const AccountKey& other) const noexcept {
                if (platform_type != other.platform_type) return platform_type < other.platform_type;
                if (account_type != other.account_type) return account_type < other.account_type;
                if (account_id != other.account_id) return account_id < other.account_id;
                return currency < other.currency;
            }
        };

        struct BalanceSnapshotEvent {
            std::int64_t ts = 0;
            std::int64_t open_ts = 0;
            AccountKey account;
            optionx::CurrencyType currency = optionx::CurrencyType::UNKNOWN;
            double open_balance = 0.0;
            bool has_open_balance = false;
            double close_balance = 0.0;
            double profit = 0.0;
            std::int64_t decision_ts = 0;
            TradeId trade_id = 0;
            std::int64_t unique_id = 0;
        };

        // One sample per instant. Choose the last per-account snapshot by the
        // decision timeline, never by cursor order (which only sees low IDs).
        static bool snapshot_before(const BalanceSnapshotEvent& a, const BalanceSnapshotEvent& b) {
            if (a.ts != b.ts) return a.ts < b.ts;
            if (a.account < b.account) return true;
            if (b.account < a.account) return false;
            if (a.decision_ts != b.decision_ts) return a.decision_ts < b.decision_ts;
            if (a.trade_id != b.trade_id) return a.trade_id < b.trade_id;
            return a.unique_id < b.unique_id;
        }

        struct OutcomeEvent {
            std::int64_t result_ts = 0;
            std::int64_t decision_ts = 0;
            TradeId trade_id = 0;
            std::int64_t unique_id = 0;
            optionx::TradeState trade_state = optionx::TradeState::UNKNOWN;
        };

        static std::int64_t outcome_result_timestamp(
                const optionx::TradeRecord& rec) noexcept {
            if (rec.close_date > 0) return rec.close_date;
            if (rec.open_date > 0) return rec.open_date;
            return optionx::select_timestamp_ms(rec, optionx::TradeRecordTimeField::AUTO);
        }

        static std::int64_t outcome_decision_timestamp(
                const optionx::TradeRecord& rec,
                std::int64_t result_ts) noexcept {
            if (rec.place_date > 0) return rec.place_date;
            if (rec.send_date > 0) return rec.send_date;
            if (rec.open_date > 0) return rec.open_date;
            return result_ts;
        }

        static OutcomeEvent make_outcome_event(
                const optionx::TradeRecord& rec) noexcept {
            const auto result_ts = outcome_result_timestamp(rec);
            return {
                result_ts,
                outcome_decision_timestamp(rec, result_ts),
                rec.trade_id,
                rec.unique_id,
                rec.trade_state
            };
        }

        static double close_balance_snapshot(
                const optionx::TradeRecord& rec) noexcept {
            return rec.close_balance;
        }

        static double convert_money(
                double value,
                optionx::CurrencyType from,
                std::int64_t timestamp_ms,
                const optionx::TradeStatsConfig& config) {
            const auto to = config.currency_matrix.base_currency;
            if (config.convert_currency) {
                value = config.convert_currency(value, from, to, timestamp_ms);
            } else if (to != optionx::CurrencyType::UNKNOWN) {
                value = config.currency_matrix.convert_to_base(value, from);
            } else if (config.convert) {
                value = config.convert(value, from);
            }
            if (!std::isfinite(value)) {
                throw std::invalid_argument("Non-finite trade valuation");
            }
            return value;
        }

        static double initial_balance_for_event(
                const BalanceSnapshotEvent& event,
                const optionx::TradeStatsConfig& config) {
            if (event.has_open_balance) {
                return convert_money(
                    event.open_balance,
                    event.currency,
                    event.open_ts > 0 ? event.open_ts : event.ts,
                    config);
            }

            const double close_balance = convert_money(
                event.close_balance,
                event.currency,
                event.ts,
                config);
            const double profit = convert_money(
                event.profit,
                event.currency,
                event.ts,
                config);
            return close_balance - profit;
        }

        static void reserve_samples(TradeChartData& chart, std::size_t count) {
            chart.x_time.reserve(count);
            chart.y_value.reserve(count);
        }

        static void append_equity_sample(
                optionx::TradeStats& stats,
                std::int64_t ts,
                double equity,
                double baseline) {
            stats.equity_curve.x_time.push_back(ts);
            stats.equity_curve.y_value.push_back(equity);
            stats.profit_curve.x_time.push_back(ts);
            stats.profit_curve.y_value.push_back(equity - baseline);
            if (baseline > 0.0) {
                stats.profit_percent_curve.x_time.push_back(ts);
                stats.profit_percent_curve.y_value.push_back(
                    ((equity - baseline) / baseline) * 100.0);
            }
        }

        static void update_equity_drawdown(
                optionx::TradeStats& stats,
                std::int64_t ts,
                double equity,
                double& peak) {
            peak = std::max(peak, equity);
            const auto dd = peak - equity;
            if (dd > stats.max_absolute_drawdown) {
                stats.max_absolute_drawdown = dd;
                stats.max_drawdown_date = ts;
            }
            if (peak > 0.0) {
                stats.max_relative_drawdown = std::max(
                    stats.max_relative_drawdown,
                    dd / peak);
            }
        }

        static void build_synthetic_curves(
                optionx::TradeStats& stats,
                const optionx::TradeStatsConfig& config,
                std::map<std::int64_t, double> realized_profit_by_ts,
                bool include_curve, bool include_drawdown) {
            if (include_curve) {
                const auto count = realized_profit_by_ts.size();
                reserve_samples(stats.equity_curve, count);
                reserve_samples(stats.profit_curve, count);
                if (config.start_balance > 0) reserve_samples(stats.profit_percent_curve, count);
            }
            double equity = config.start_balance;
            double peak = config.start_balance;
            for (const auto& kv : realized_profit_by_ts) {
                const auto ts = kv.first;
                equity += kv.second;
                if (include_curve) append_equity_sample(stats, ts, equity, config.start_balance);
                if (include_drawdown) update_equity_drawdown(stats, ts, equity, peak);
            }
        }

        static void build_record_balance_curves(
                optionx::TradeStats& stats,
                const optionx::TradeStatsConfig& config,
                std::vector<BalanceSnapshotEvent> events,
                bool include_curve, bool include_drawdown) {
            if (events.empty()) return;

            std::stable_sort(events.begin(), events.end(), snapshot_before);

            bool has_baseline = false;
            double baseline = 0.0;
            double peak = 0.0;

            for (std::size_t i = 0; i < events.size();) {
                const auto ts = events[i].ts;
                double equity = 0.0;
                do {
                    const auto& event = events[i];
                    if (!has_baseline) {
                        baseline = initial_balance_for_event(event, config);
                        peak = baseline;
                        has_baseline = true;
                    }
                    equity = convert_money(
                        event.close_balance,
                        event.currency,
                        event.ts,
                        config);
                    ++i;
                } while (i < events.size() && events[i].ts == ts);

                if (include_curve) append_equity_sample(stats, ts, equity, baseline);
                if (include_drawdown) update_equity_drawdown(stats, ts, equity, peak);
            }
        }

        static void build_portfolio_balance_curves(
                optionx::TradeStats& stats,
                const optionx::TradeStatsConfig& config,
                std::vector<BalanceSnapshotEvent> events,
                bool include_curve, bool include_drawdown) {
            if (events.empty()) return;

            std::stable_sort(events.begin(), events.end(), snapshot_before);

            std::map<AccountKey, double> account_balances;
            double baseline = 0.0;
            double equity = 0.0;
            double peak = 0.0;

            for (std::size_t i = 0; i < events.size();) {
                const auto ts = events[i].ts;
                do {
                    const auto& event = events[i];
                    const double close_balance = convert_money(
                        event.close_balance,
                        event.currency,
                        event.ts,
                        config);

                    auto account_it = account_balances.find(event.account);
                    if (account_it == account_balances.end()) {
                        const double initial_balance = initial_balance_for_event(event, config);
                        baseline += initial_balance;
                        equity += initial_balance;
                        account_it = account_balances.emplace(event.account, initial_balance).first;
                        // New account capital is not a gain that can offset a loss.
                        peak += initial_balance;
                    }

                    equity += close_balance - account_it->second;
                    account_it->second = close_balance;
                    ++i;
                } while (i < events.size() && events[i].ts == ts);

                if (include_curve) append_equity_sample(stats, ts, equity, baseline);
                if (include_drawdown) update_equity_drawdown(stats, ts, equity, peak);
            }
        }

        static void recount_series(
                std::vector<OutcomeEvent> events,
                optionx::TradeSeriesStats& series) {
            // Series need a sequence. Result time is primary; when several
            // trades resolve at the same moment, use the decision timeline
            // instead of inventing a monetary intra-timestamp order.
            std::stable_sort(
                events.begin(),
                events.end(),
                [](const OutcomeEvent& lhs, const OutcomeEvent& rhs) {
                    if (lhs.result_ts != rhs.result_ts) return lhs.result_ts < rhs.result_ts;
                    if (lhs.decision_ts != rhs.decision_ts) return lhs.decision_ts < rhs.decision_ts;
                    if (lhs.trade_id != rhs.trade_id) return lhs.trade_id < rhs.trade_id;
                    return lhs.unique_id < rhs.unique_id;
                });

            std::uint64_t cur_win = 0, cur_loss = 0;
            std::uint64_t max_w = 0, max_l = 0;
            std::uint64_t count_w = 0, count_l = 0;
            std::uint64_t total_w_len = 0, total_l_len = 0;

            for (const auto& event : events) {
                if (event.trade_state == optionx::TradeState::WIN) {
                    if (cur_loss > 0) {
                        ++count_l;
                        max_l = std::max(max_l, cur_loss);
                        total_l_len += cur_loss;
                        cur_loss = 0;
                    }
                    ++cur_win;
                } else if (event.trade_state == optionx::TradeState::LOSS) {
                    if (cur_win > 0) {
                        ++count_w;
                        max_w = std::max(max_w, cur_win);
                        total_w_len += cur_win;
                        cur_win = 0;
                    }
                    ++cur_loss;
                } else {
                    // Standoff / refund / error: close both series
                    if (cur_win > 0) {
                        ++count_w;
                        max_w = std::max(max_w, cur_win);
                        total_w_len += cur_win;
                        cur_win = 0;
                    }
                    if (cur_loss > 0) {
                        ++count_l;
                        max_l = std::max(max_l, cur_loss);
                        total_l_len += cur_loss;
                        cur_loss = 0;
                    }
                }
            }

            // Close trailing series
            if (cur_win > 0) {
                ++count_w;
                max_w = std::max(max_w, cur_win);
                total_w_len += cur_win;
            }
            if (cur_loss > 0) {
                ++count_l;
                max_l = std::max(max_l, cur_loss);
                total_l_len += cur_loss;
            }

            series.max_win_series = max_w;
            series.max_loss_series = max_l;
            series.total_win_series = count_w;
            series.total_loss_series = count_l;
            series.avg_win_series = count_w ? static_cast<double>(total_w_len) / count_w : 0.0;
            series.avg_loss_series = count_l ? static_cast<double>(total_l_len) / count_l : 0.0;
            series.current_series = (cur_win > 0) ? cur_win : cur_loss;
            series.current_is_win = (cur_win > 0);
        }
    };

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_HPP_INCLUDED
