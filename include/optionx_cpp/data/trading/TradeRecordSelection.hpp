#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_SELECTION_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_SELECTION_HPP_INCLUDED

/// \file TradeRecordSelection.hpp
/// \brief Shared time, status and field predicates for local trade history.

#include <cstdint>
#include <optional>

#include "TradeRecordTimeRange.hpp"
#include "TradeTimeZone.hpp"
#include "TradeRecordFilter.hpp"
#include "TradeRecord.hpp"

namespace optionx {

    /// \brief Extracts the selected timestamp from a TradeRecord.
    /// \param record Trade record to inspect.
    /// \param field Which timestamp field to use.
    /// \return The selected timestamp in milliseconds, or 0 if unavailable.
    inline std::int64_t select_timestamp_ms(
            const TradeRecord& record,
            TradeRecordTimeField field) noexcept {
        switch (field) {
            case TradeRecordTimeField::PLACE_DATE:
                return record.place_date;
            case TradeRecordTimeField::SEND_DATE:
                return record.send_date;
            case TradeRecordTimeField::OPEN_DATE:
                return record.open_date;
            case TradeRecordTimeField::CLOSE_DATE:
                return record.close_date;
            case TradeRecordTimeField::AUTO:
            default:
                if (record.place_date > 0) return record.place_date;
                if (record.send_date > 0) return record.send_date;
                if (record.open_date > 0) return record.open_date;
                if (record.close_date > 0) return record.close_date;
                return 0;
        }
    }

    /// \struct TradeRecordSelection
    /// \brief Which snapshots to read, independent of sorting, paging and metrics.
    struct TradeRecordSelection {
        std::int64_t start_ms = 0; ///< UTC, inclusive.
        std::int64_t stop_ms = 0;  ///< UTC, exclusive unless CLOSED.
        std::optional<TimeRangeMode> range_mode; ///< Infer NONE for zero bounds, HALF_OPEN otherwise.
        TradeRecordTimeField time_field = TradeRecordTimeField::AUTO;
        TradeTimeZone time_zone; ///< Local calendar predicates and reporting buckets.
        TradeRecordFilter filter;
        bool fix_stale_status = false;  ///< Project stale copies before state predicates.
        std::int64_t wait_status_sec = 30;

        /// \brief Explicit modes always win, including NONE and CLOSED [0,0].
        TimeRangeMode resolved_range_mode() const noexcept {
            return range_mode.value_or(start_ms == 0 && stop_ms == 0
                ? TimeRangeMode::NONE : TimeRangeMode::HALF_OPEN);
        }

        /// \brief Validates the local query, not the broker history contract.
        bool valid() const noexcept {
            const auto mode = resolved_range_mode();
            if (mode != TimeRangeMode::NONE && mode != TimeRangeMode::HALF_OPEN &&
                mode != TimeRangeMode::CLOSED) return false;
            if (mode != TimeRangeMode::NONE && start_ms > stop_ms) return false;
            if (time_field < TradeRecordTimeField::AUTO ||
                time_field > TradeRecordTimeField::CLOSE_DATE) return false;
            if (filter.use_second_of_day &&
                (filter.start_second_of_day < 0 || filter.start_second_of_day >= 86400 ||
                 filter.stop_second_of_day < 0 || filter.stop_second_of_day >= 86400)) return false;
            return !fix_stale_status || wait_status_sec >= 0;
        }
    };

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_SELECTION_HPP_INCLUDED
