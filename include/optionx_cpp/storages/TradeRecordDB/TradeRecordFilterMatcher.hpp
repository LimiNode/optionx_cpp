#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_FILTER_MATCHER_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_FILTER_MATCHER_HPP_INCLUDED

/// \file TradeRecordFilterMatcher.hpp
/// \brief Applies TradeRecordFilter predicates to individual TradeRecord objects.

#include <cstdint>
#include <cstddef>
#include <algorithm>
#include <optional>
#include <vector>

#include <time_shield.hpp>

#include <optionx_cpp/data/trading.hpp>

namespace optionx::storage {

    /// \class TradeRecordFilterMatcher
    /// \brief Static helper for matching TradeRecord objects against a query or filter.
    class TradeRecordFilterMatcher {
    public:
        /// \brief Matches a record against a full query (time range + filter).
        /// \param record Trade record to test.
        /// \param query Query containing time range, time field, range mode, and filter.
        /// \return True if the record satisfies both time range and all active filter predicates.
        static bool match(const TradeRecord& record, const TradeRecordQuery& query) noexcept {
            return match(record, query.selection);
        }

        /// \brief Tests time and field predicates on the supplied snapshot.
        static bool match(const TradeRecord& record, const TradeRecordSelection& selection) noexcept {
            const auto ts = select_timestamp_ms(record, selection.time_field);
            const auto mode = selection.resolved_range_mode();
            if (mode != TimeRangeMode::NONE) {
                if (ts < selection.start_ms) return false;
                if (mode == TimeRangeMode::CLOSED ? ts > selection.stop_ms : ts >= selection.stop_ms) {
                    return false;
                }
            }
            return match_filter(record, selection.filter, selection.time_zone, ts);
        }

        /// \brief Matches a record against a TradeRecordFilter with optional timezone.
        /// \param record Trade record to test.
        /// \param filter Filter predicates.
        /// \param time_zone Local-time context for component filters.
        /// \param selected_ms Pre-computed selected timestamp; absent means AUTO.
        /// \return True if the record passes all active filter predicates.
        static bool match_filter(
                const TradeRecord& record,
                const TradeRecordFilter& filter,
                const optionx::TradeTimeZone& time_zone = optionx::TradeTimeZone::utc(),
                std::optional<std::int64_t> selected_ms = std::nullopt) noexcept {

            if (!accepts(filter.platform_types, filter.excluded_platform_types, record.platform_type)) return false;
            if (!accepts(filter.account_types, filter.excluded_account_types, record.account_type)) return false;
            if (!accepts(filter.trade_currencies, filter.excluded_trade_currencies, record.currency)) return false;
            if (!accepts(filter.option_types, filter.excluded_option_types, record.option_type)) return false;
            if (!accepts(filter.order_types, filter.excluded_order_types, record.order_type)) return false;
            if (!accepts(filter.trade_states, filter.excluded_trade_states, record.trade_state)) return false;
            if (!accepts(filter.error_codes, filter.excluded_error_codes, record.error_code)) return false;

            if (!accepts(filter.symbols, filter.excluded_symbols, record.symbol)) return false;
            if (!accepts(filter.signal_names, filter.excluded_signal_names, record.signal_name)) return false;
            if (!accepts(filter.user_data, filter.excluded_user_data, record.user_data)) return false;
            if (!accepts(filter.mm_group_names, filter.excluded_mm_group_names, record.mm_group_name)) return false;

            if (!accepts(filter.account_ids, filter.excluded_account_ids, record.account_id)) return false;
            if (!accepts(filter.option_ids, filter.excluded_option_ids, record.option_id)) return false;
            if (!accepts(filter.trade_ids, filter.excluded_trade_ids, record.trade_id)) return false;
            if (!accepts(filter.signal_ids, filter.excluded_signal_ids, record.signal_id)) return false;
            if (!accepts(filter.unique_ids, filter.excluded_unique_ids, record.unique_id)) return false;

            if (!accepts(filter.durations, filter.excluded_durations, record.duration)) return false;
            if (!accepts(filter.mm_steps, filter.excluded_mm_steps, record.mm_step)) return false;

            if (filter.only_terminal && !optionx::is_terminal_trade_state(record.trade_state)) return false;
            if (filter.only_non_terminal && optionx::is_terminal_trade_state(record.trade_state)) return false;

            if (filter.only_last_in_group && !record.last_in_group()) return false;
            if (filter.only_first_mm_step && record.mm_step != 0) return false;

            // Scalar range checks
            if (filter.min_amount && record.amount < *filter.min_amount) return false;
            if (filter.max_amount && record.amount > *filter.max_amount) return false;
            if (filter.min_payout && record.payout < *filter.min_payout) return false;
            if (filter.max_payout && record.payout > *filter.max_payout) return false;
            if (filter.min_profit && record.profit < *filter.min_profit) return false;
            if (filter.max_profit && record.profit > *filter.max_profit) return false;
            if ((filter.min_balance || filter.max_balance) && !record.has_close_balance()) return false;
            if (filter.min_balance && record.close_balance < *filter.min_balance) return false;
            if (filter.max_balance && record.close_balance > *filter.max_balance) return false;

            if (filter.min_ping && record.ping < *filter.min_ping) return false;
            if (filter.max_ping && record.ping > *filter.max_ping) return false;
            if (filter.min_delay && record.delay < *filter.min_delay) return false;
            if (filter.max_delay && record.delay > *filter.max_delay) return false;

            // Local-time component filters
            if (filter.use_second_of_day || !filter.hours.empty() || !filter.excluded_hours.empty() ||
                !filter.weekdays.empty() || !filter.excluded_weekdays.empty() ||
                !filter.month_days.empty() || !filter.excluded_month_days.empty() ||
                !filter.months.empty() || !filter.excluded_months.empty()) {
                const auto ts = selected_ms ? *selected_ms : select_timestamp_ms(record, TradeRecordTimeField::AUTO);
                if (ts <= 0) return false;
                const auto local_ms = time_zone.to_local_ms(ts);
                const auto sec = time_shield::ms_to_sec<time_shield::ts_t>(local_ms);
                const auto dt = time_shield::to_date_time<time_shield::DateTimeStruct>(sec);

                const auto hour = static_cast<std::uint32_t>(dt.hour);
                const auto weekday = static_cast<std::uint32_t>(time_shield::weekday_of_ts(sec));
                const auto month_day = static_cast<std::uint32_t>(dt.day);
                const auto month = static_cast<std::uint32_t>(dt.mon);
                const auto second_of_day = static_cast<std::int64_t>(
                    dt.hour * 3600 + dt.min * 60 + dt.sec);

                if (!accepts(filter.hours, filter.excluded_hours, hour)) return false;
                if (!accepts(filter.weekdays, filter.excluded_weekdays, weekday)) return false;
                if (!accepts(filter.month_days, filter.excluded_month_days, month_day)) return false;
                if (!accepts(filter.months, filter.excluded_months, month)) return false;

                if (filter.use_second_of_day) {
                    if (!optionx::match_second_of_day(second_of_day,
                            filter.start_second_of_day, filter.stop_second_of_day)) {
                        return false;
                    }
                }
            }

            return true;
        }

    private:
        template<class T>
        static bool accepts(const std::vector<T>& allowed, const std::vector<T>& excluded,
                            const T& value) noexcept {
            const auto contains = [&](const auto& values) {
                return std::find(values.begin(), values.end(), value) != values.end();
            };
            return (allowed.empty() || contains(allowed)) && !contains(excluded);
        }
    };

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_FILTER_MATCHER_HPP_INCLUDED
