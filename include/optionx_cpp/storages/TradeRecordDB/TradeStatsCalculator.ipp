#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_IPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_IPP_INCLUDED

/// \file TradeStatsCalculator.ipp
/// \brief Shared streaming reductions and chronological report finalization.

namespace optionx::storage {

    template<class Enumerate>
    inline TradeStats TradeStatsCalculator::calculate(
            const TradeStatsQuery& query, Enumerate&& enumerate) {
        const auto& config = query.config;
        const auto& zone = query.selection.time_zone;
        const auto needs = [&](TradeMetric metric) {
            return std::find(query.metrics.begin(), query.metrics.end(), metric) != query.metrics.end();
        };
        const bool money = needs(TradeMetric::PROFIT);
        const bool series = needs(TradeMetric::SERIES);
        const bool periods = needs(TradeMetric::PROFIT_PERIODS);
        const bool drawdown = needs(TradeMetric::DRAWDOWN);
        const bool equity = needs(TradeMetric::EQUITY_CURVE);
        const bool balance = equity || drawdown;
        const bool free_funds = needs(TradeMetric::FREE_FUNDS) &&
            config.balance_mode == TradeStatsBalanceMode::SWEEP_LINE;
        const bool value_results = money || balance || periods || free_funds;

        TradeStats stats;
        const TradeMetaStatsCalculator::Groups groups(query.group_by, stats);
        std::map<std::int64_t, double> realized_profit_by_ts;
        std::map<std::int64_t, double> daily_profit_map;
        std::map<std::int64_t, double> hourly_profit_map;
        std::uint64_t volume_trade_count = 0;
        std::optional<CurrencyType> native_currency;
        struct Event {
            std::int64_t ts;
            double delta;
        };
        std::vector<Event> events;
        std::vector<BalanceSnapshotEvent> balance_events;
        std::vector<OutcomeEvent> outcome_events;

        enumerate([&](const TradeRecord& rec) {
            if (!detail::selected_for_stats(rec, config)) return;
            double net = 0.0;
            if (value_results && is_result_state(rec.trade_state)) {
                if (!config.convert && !config.convert_currency &&
                    config.currency_matrix.base_currency == CurrencyType::UNKNOWN) {
                    if (native_currency && *native_currency != rec.currency) {
                        throw std::invalid_argument("Mixed trade currencies require a conversion policy");
                    }
                    native_currency = rec.currency;
                }
                const auto curve_ts = rec.close_date > 0 ? rec.close_date : rec.open_date;
                const auto amount_ts = rec.open_date > 0 ? rec.open_date : curve_ts;
                const bool lock_stake = free_funds && rec.open_date > 0;
                const auto amount = money || lock_stake
                    ? convert_money(rec.amount, rec.currency, amount_ts, config) : 0.0;
                const auto profit = convert_money(rec.profit, rec.currency, curve_ts, config);
                if (money) {
                    net = profit;
                    ++volume_trade_count;
                    stats.total_volume += amount;
                    if (profit > 0.0) stats.gross_profit += profit;
                    if (profit < 0.0) stats.gross_loss += -profit;
                    stats.max_profit_trade = std::max(stats.max_profit_trade, profit);
                    stats.max_loss_trade = std::min(stats.max_loss_trade, profit);
                }
                if (curve_ts > 0) {
                    if (balance && config.equity_mode == TradeStatsEquityMode::SYNTHETIC_PROFIT) {
                        realized_profit_by_ts[curve_ts] += profit;
                    } else if (balance && rec.has_close_balance()) {
                        const AccountKey account{rec.platform_type, rec.account_type, rec.account_id, rec.currency};
                        if (config.equity_mode == TradeStatsEquityMode::RECORD_BALANCE && !balance_events.empty()) {
                            const auto& first = balance_events.front().account;
                            if (account < first || first < account) {
                                throw std::invalid_argument(
                                    "RECORD_BALANCE requires one account key; use PORTFOLIO_BALANCE for multiple accounts");
                            }
                        }
                        balance_events.push_back({
                            curve_ts, amount_ts, account,
                            rec.currency, rec.open_balance, rec.has_open_balance(),
                            close_balance_snapshot(rec), rec.profit,
                            outcome_decision_timestamp(rec, curve_ts), rec.trade_id, rec.unique_id});
                    }
                    if (periods) {
                        daily_profit_map[zone.start_of_local_day_utc_ms(curve_ts)] += profit;
                        hourly_profit_map[zone.start_of_local_hour_utc_ms(curve_ts)] += profit;
                    }
                }
                if (free_funds && curve_ts > 0) {
                    // A close-only history row has no earlier stake lock to release.
                    if (lock_stake) events.push_back({rec.open_date, -amount});
                    events.push_back({curve_ts, lock_stake ? amount + profit : profit});
                }
            }

            stats.total.add(rec, net);
            if (rec.order_type == OrderType::BUY) stats.buy.add(rec, net);
            else if (rec.order_type == OrderType::SELL) stats.sell.add(rec, net);
            groups.add(stats, rec, net, query.selection);
            if (series && is_terminal_trade_state(rec.trade_state)) {
                outcome_events.push_back(make_outcome_event(rec));
            }
        });

        if (series) recount_series(std::move(outcome_events), stats.series);
        stats.total.calc();
        stats.buy.calc();
        stats.sell.calc();
        TradeMetaStatsCalculator::Groups::finish(stats);
        stats.total_profit = stats.total.total_profit;
        if (volume_trade_count) {
            stats.profit_factor = stats.gross_loss > 0.0
                ? stats.gross_profit / stats.gross_loss
                : (stats.gross_profit > 0.0 ? std::numeric_limits<double>::infinity() : 0.0);
            stats.average_amount = stats.total_volume / static_cast<double>(volume_trade_count);
            stats.average_profit = stats.total_profit / static_cast<double>(volume_trade_count);
            stats.average_profit_per_trade = stats.average_profit;
        }
        if (balance) {
            if (config.equity_mode == TradeStatsEquityMode::RECORD_BALANCE) {
                build_record_balance_curves(stats, config, std::move(balance_events), equity, drawdown);
            } else if (config.equity_mode == TradeStatsEquityMode::PORTFOLIO_BALANCE) {
                build_portfolio_balance_curves(stats, config, std::move(balance_events), equity, drawdown);
            } else {
                build_synthetic_curves(stats, config, std::move(realized_profit_by_ts), equity, drawdown);
            }
        }
        // Fill chart data
        for (const auto& kv : daily_profit_map) {
            stats.daily_profit.x_time.push_back(kv.first);
            stats.daily_profit.y_value.push_back(kv.second);
        }
        for (const auto& kv : hourly_profit_map) {
            stats.hourly_profit.x_time.push_back(kv.first);
            stats.hourly_profit.y_value.push_back(kv.second);
        }

        // Sweep-line free-funds curve
        if (!events.empty()) {
            std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
                return a.ts < b.ts;
            });

            // The output may be far smaller than the two events per trade.
            std::size_t samples = 1;
            for (std::size_t i = 1; i < events.size(); ++i) {
                if (events[i - 1].ts != events[i].ts) ++samples;
            }
            reserve_samples(stats.free_funds_curve, samples);

            double free_funds = config.start_balance;
            double peak_free = config.start_balance;

            for (std::size_t i = 0; i < events.size();) {
                const auto ts = events[i].ts;
                double delta = 0.0;

                do {
                    delta += events[i].delta;
                    ++i;
                } while (i < events.size() && events[i].ts == ts);

                free_funds += delta;
                peak_free = std::max(peak_free, free_funds);

                const auto dd = peak_free - free_funds;
                if (dd > stats.max_absolute_drawdown_free) {
                    stats.max_absolute_drawdown_free = dd;
                    stats.max_drawdown_date_free = ts;
                }
                if (peak_free > 0.0) {
                    stats.max_relative_drawdown_free = std::max(
                        stats.max_relative_drawdown_free, dd / peak_free);
                }

                stats.free_funds_curve.x_time.push_back(ts);
                stats.free_funds_curve.y_value.push_back(free_funds);
            }
        }

        return stats;
    }

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_STATS_CALCULATOR_IPP_INCLUDED
