#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_META_STATS_CALCULATOR_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_META_STATS_CALCULATOR_HPP_INCLUDED

/// \file TradeMetaStatsCalculator.hpp
/// \brief Computes meta-statistics (available values + per-value breakdowns) over trade records.

#include <array>
#include <map>
#include <type_traits>
#include <vector>

#include <optionx_cpp/data/trading.hpp>
#include "TradeStatsCalculator.hpp"

namespace optionx::storage {

    /// \class TradeMetaStatsCalculator
    /// \brief Static calculator producing per-dimension statistics (meta-analysis).
    class TradeMetaStatsCalculator {
    public:
        /// \brief Full standalone reports per dimension. Use get_stats for compact groups.
        static TradeMetaStats calc(const std::vector<TradeRecord>& records,
                                   const TradeStatsConfig& config = {},
                                   const TradeRecordSelection& selection = {}) {
            const auto query = TradeStatsCalculator::full_query(config, selection);
            if (!query.valid()) throw std::invalid_argument("Invalid statistics query");
            TradeMetaStats meta;
            using Rows = std::vector<const TradeRecord*>;
            std::vector<TradeRecord> projected;
            Rows selected;
            // Pointers normally refer to caller-owned rows. Projection can yield
            // temporary copies, so keep that optional view alive until completion.
            TradeStatsCalculator::for_each_selected(records, selection, [&](const TradeRecord& rec) {
                if (!detail::selected_for_stats(rec, config)) return;
                if (selection.fix_stale_status) projected.push_back(rec);
                else selected.push_back(&rec);
                if (rec.account_type == AccountType::DEMO) meta.has_demo = true;
                if (rec.account_type == AccountType::REAL) meta.has_real = true;
            });
            for (const auto& rec : projected) selected.push_back(&rec);

            const auto report = [&](Rows rows) {
                return TradeStatsCalculator::calculate(query, [&](auto&& accept) {
                    for (const auto* row : rows) accept(*row);
                });
            };
            const auto partition = [&](auto member, auto& keys, auto& output, bool omit_default) {
                using Key = typename std::decay_t<decltype(keys)>::value_type;
                std::map<Key, Rows> groups;
                for (const auto* row : selected) {
                    const auto& key = row->*member;
                    if (!omit_default || key != Key{}) groups[key].push_back(row);
                }
                output.reserve(groups.size());
                for (auto& pair : groups) {
                    keys.push_back(pair.first);
                    output.push_back(report(std::move(pair.second)));
                }
            };
            partition(&TradeRecord::platform_type, meta.platforms, meta.platform_stats, false);
            partition(&TradeRecord::account_type, meta.accounts, meta.account_stats, false);
            partition(&TradeRecord::currency, meta.currencies, meta.currency_stats, false);
            partition(&TradeRecord::symbol, meta.symbols, meta.symbol_stats, true);
            partition(&TradeRecord::signal_name, meta.signals, meta.signal_stats, true);
            partition(&TradeRecord::duration, meta.durations, meta.duration_stats, true);

            std::array<Rows, 24> hours;
            std::array<Rows, 7> weekdays;
            for (const auto* row : selected) {
                const auto ts = select_timestamp_ms(*row, selection.time_field);
                if (ts <= 0) continue;
                const auto local_ms = selection.time_zone.to_local_ms(ts);
                const auto sec = time_shield::ms_to_sec<time_shield::ts_t>(local_ms);
                const auto dt = time_shield::to_date_time<time_shield::DateTimeStruct>(sec);
                hours.at(dt.hour).push_back(row);
                weekdays.at(time_shield::weekday_of_ts(sec)).push_back(row);
            }
            // Release each pointer partition as its full report is produced.
            Rows{}.swap(selected);
            meta.hour_stats.reserve(hours.size());
            meta.weekday_stats.reserve(weekdays.size());
            for (auto& rows : hours) meta.hour_stats.push_back(report(std::move(rows)));
            for (auto& rows : weekdays) meta.weekday_stats.push_back(report(std::move(rows)));
            return meta;
        }

    private:
        friend class TradeStatsCalculator;

        // Compile the independent dimensions once. Repeating an axis is idempotent.
        struct Groups {
            using G = TradeStatsGroup;
            std::array<bool, static_cast<std::size_t>(G::SECOND_OF_DAY) + 1> active{};
            bool clock = false;

            explicit Groups(const std::vector<G>& axes, TradeStats& stats) {
                for (auto axis : axes) {
                    active[static_cast<std::size_t>(axis)] = true;
                    if (axis >= G::HOUR) clock = true;
                }
                if (has(G::SECOND_OF_DAY)) stats.by_sec.resize(86400);
                if (has(G::MINUTE_OF_DAY)) stats.by_min.resize(1440);
                if (has(G::HOUR)) stats.by_hour.resize(24);
                if (has(G::WEEKDAY)) stats.by_weekday.resize(7);
                if (has(G::MONTH_DAY)) stats.by_month_day.resize(31);
                if (has(G::MONTH)) stats.by_month.resize(12);
                if (has(G::SECOND)) stats.by_second.resize(60);
            }

            bool has(G axis) const noexcept {
                return active[static_cast<std::size_t>(axis)];
            }

            void add(TradeStats& stats, const TradeRecord& rec, double profit,
                     const TradeRecordSelection& selection) const {
                if (has(G::SYMBOL) && !rec.symbol.empty()) stats.by_symbol[rec.symbol].add(rec, profit);
                if (has(G::SIGNAL_NAME) && !rec.signal_name.empty()) stats.by_signal[rec.signal_name].add(rec, profit);
                if (has(G::SIGNAL_ID)) stats.by_signal_id[rec.signal_id].add(rec, profit);
                if (has(G::PLATFORM_TYPE)) stats.by_platform[rec.platform_type].add(rec, profit);
                if (has(G::ACCOUNT_TYPE)) stats.by_account_type[rec.account_type].add(rec, profit);
                if (has(G::ACCOUNT_ID)) stats.by_account_id[rec.account_id].add(rec, profit);
                if (has(G::TRADE_CURRENCY)) stats.by_currency[rec.currency].add(rec, profit);
                if (has(G::DURATION) && rec.duration > 0) stats.by_duration[rec.duration].add(rec, profit);
                if (has(G::MM_STEP)) stats.by_mm_step[rec.mm_step].add(rec, profit);
                if (has(G::PING) && rec.ping > 0 && is_result_state(rec.trade_state)) {
                    stats.ping.by_ping_ms[rec.ping].add(rec, profit);
                }
                if (!clock) return;
                const auto ts = select_timestamp_ms(rec, selection.time_field);
                if (ts <= 0) return;
                const auto local_ms = selection.time_zone.to_local_ms(ts);
                const auto sec = time_shield::ms_to_sec<time_shield::ts_t>(local_ms);
                const auto dt = time_shield::to_date_time<time_shield::DateTimeStruct>(sec);
                const auto put = [&](auto& bins, std::size_t index) {
                    if (index < bins.size()) bins[index].add(rec, profit);
                };
                put(stats.by_sec, dt.hour * 3600 + dt.min * 60 + dt.sec);
                put(stats.by_min, dt.hour * 60 + dt.min);
                put(stats.by_hour, dt.hour);
                if (has(G::WEEKDAY)) put(stats.by_weekday, time_shield::weekday_of_ts(sec));
                put(stats.by_month_day, dt.day - 1);
                put(stats.by_month, dt.mon - 1);
                put(stats.by_second, dt.sec);
            }

            static void finish(TradeStats& stats) {
                const auto finish_map = [](auto& map) {
                    for (auto& pair : map) pair.second.calc();
                };
                finish_map(stats.by_symbol);
                finish_map(stats.by_signal);
                finish_map(stats.by_signal_id);
                finish_map(stats.by_account_type);
                finish_map(stats.by_account_id);
                finish_map(stats.by_platform);
                finish_map(stats.by_currency);
                finish_map(stats.by_duration);
                finish_map(stats.by_mm_step);
                finish_map(stats.ping.by_ping_ms);
                for (auto* values : {&stats.by_sec, &stats.by_min, &stats.by_hour, &stats.by_weekday,
                                     &stats.by_month_day, &stats.by_month, &stats.by_second}) {
                    for (auto& value : *values) value.calc();
                }
            }
        };
    };

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_META_STATS_CALCULATOR_HPP_INCLUDED
