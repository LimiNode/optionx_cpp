#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_DETAIL_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_DETAIL_HPP_INCLUDED

/// \file detail.hpp
/// \brief Internal helpers used only by TradeRecordDB.

#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

#include <time_shield/conversions/time_unit_conversions.hpp>

#include "data.hpp"

namespace optionx::storage::detail {

    /// \brief Select candidates before checking their other, possibly conflicting, fields.
    inline bool overlaps_broker_key(const TradeRecord& a, const TradeRecord& b) noexcept {
        const auto different = [](const auto& x, const auto& y) {
            using Value = std::decay_t<decltype(x)>;
            return x != Value{} && y != Value{} && x != y;
        };
        if (different(a.platform_type, b.platform_type) ||
            different(a.account_id, b.account_id) ||
            different(a.account_type, b.account_type)) return false;

        const bool same_hash = !a.option_hash.empty() && a.option_hash == b.option_hash;
        // SIM command numbers repeat across instances and runs. An old row
        // lacking its full key cannot prove a distinct run.
        if (a.platform_type == PlatformType::SIMULATOR &&
            b.platform_type == PlatformType::SIMULATOR &&
            !a.option_hash.empty() && !b.option_hash.empty()) return same_hash;
        return same_hash || (a.option_id != 0 && a.option_id == b.option_id);
    }

    /// \brief An inferred match may fill gaps but must retain all known identity evidence.
    inline bool conflicting_correlation(
            const TradeRecord& incoming, const TradeRecord& stored) noexcept {
        // A missing value is a wildcard only in the stored snapshot. Otherwise
        // a sparse update could erase the evidence needed to reject a later match.
        const auto conflict = [](const auto& next, const auto& prior) {
            using Value = std::decay_t<decltype(prior)>;
            return prior != Value{} && next != prior;
        };
        return (stored.unique_id > 0 && incoming.unique_id != stored.unique_id) ||
               conflict(incoming.account_id, stored.account_id) ||
               conflict(incoming.signal_id, stored.signal_id) ||
               conflict(incoming.platform_type, stored.platform_type) ||
               conflict(incoming.account_type, stored.account_type) ||
               conflict(incoming.option_id, stored.option_id) ||
               conflict(incoming.option_hash, stored.option_hash) ||
               conflict(incoming.unique_hash, stored.unique_hash) ||
               conflict(incoming.symbol, stored.symbol) ||
               conflict(incoming.currency, stored.currency) ||
               conflict(incoming.order_type, stored.order_type) ||
               conflict(incoming.option_type, stored.option_type);
    }

    /// \brief Apply only broker-observable fields; missing correlation is not a deletion.
    inline bool merge_history_row(TradeRecord& row, const TradeRecord& stored) {
        TradeRecord merged = stored;
        if (row.unique_id) merged.unique_id = row.unique_id;
        if (!row.unique_hash.empty()) merged.unique_hash = row.unique_hash;
        if (row.signal_id) merged.signal_id = row.signal_id;
        if (row.option_id) merged.option_id = row.option_id;
        if (!row.option_hash.empty()) merged.option_hash = row.option_hash;
        if (!row.symbol.empty()) merged.symbol = row.symbol;
        if (row.currency != CurrencyType::UNKNOWN) merged.currency = row.currency;
        if (row.order_type != OrderType::UNKNOWN) merged.order_type = row.order_type;
        if (row.option_type != OptionType::UNKNOWN) merged.option_type = row.option_type;
        merged.platform_type = row.platform_type;
        merged.account_id = row.account_id;
        merged.account_type = row.account_type;
        if (conflicting_correlation(merged, stored)) return false;
        if (is_result_state(stored.trade_state) && row.trade_state != TradeState::UNKNOWN &&
            (row.trade_state != stored.trade_state || row.profit != stored.profit)) return false;

        if (row.amount > 0) merged.amount = row.amount;
        if (row.duration && !merged.duration) merged.duration = row.duration;
        if (row.open_date > 0) merged.open_date = row.open_date;
        if (row.close_date > 0) merged.close_date = row.close_date;
        if (row.open_price != 0) merged.open_price = row.open_price;
        if (row.close_price != 0) merged.close_price = row.close_price;
        if (row.payout != 0) merged.payout = row.payout;
        if (row.has_open_balance()) merged.set_open_balance(row.open_balance);
        if (row.has_close_balance()) merged.set_close_balance(row.close_balance);
        if (row.spread.raw || row.spread.digits) merged.spread = row.spread;
        if (row.trade_state != TradeState::UNKNOWN) {
            merged.trade_state = row.trade_state;
            merged.error_code = row.error_code;
            merged.error_desc = row.error_desc;
            if (is_result_state(row.trade_state)) merged.profit = row.profit;
        }
        if (row.live_state != TradeState::UNKNOWN) merged.live_state = row.live_state;
        else if (is_result_state(row.trade_state)) merged.live_state = row.trade_state;
        row = std::move(merged);
        return true;
    }

    /// \brief Selects canonical timestamp used by TradeRecordDB timestamp queries.
    ///
    /// Order of precedence for AUTO mode: place_date -> send_date -> open_date -> close_date.
    /// The backend must set place_date before writing a record; otherwise the record may not be found by range queries.
    inline std::int64_t selected_timestamp_ms(const TradeRecord& record) noexcept {
        return select_timestamp_ms(record, TradeRecordTimeField::AUTO);
    }

    /// \brief Whether the selected timestamps are monotone between indexed minutes.
    inline bool in_minute_order(const TradeRecordSelection& selection) noexcept {
        return selection.time_field == TradeRecordTimeField::AUTO ||
            (selection.time_field == TradeRecordTimeField::PLACE_DATE &&
             selection.resolved_range_mode() != TimeRangeMode::NONE && selection.start_ms > 0);
    }

    constexpr std::uint32_t kMinutesBias = 0x80000000u;

    /// \brief Biases a signed unix-minutes value for unsigned MDBX ordering.
    inline std::uint32_t bias_minutes(std::int32_t m) noexcept {
        return static_cast<std::uint32_t>(m) + kMinutesBias;
    }

    /// \brief Reverses bias_minutes to recover signed unix-minutes.
    inline std::int32_t unbias_minutes(std::uint32_t b) noexcept {
        return static_cast<std::int32_t>(b - kMinutesBias);
    }

    /// \brief Builds a composite uint64_t key from unix minutes and trade index.
    inline std::uint64_t make_composite_key(std::int32_t unix_minutes, std::uint32_t trade_index) noexcept {
        return (static_cast<std::uint64_t>(bias_minutes(unix_minutes)) << 32) | trade_index;
    }

    /// \brief Extracts unix minutes from a composite key.
    inline std::int32_t composite_key_minutes(std::uint64_t key) noexcept {
        return unbias_minutes(static_cast<std::uint32_t>(key >> 32));
    }

    /// \brief Converts milliseconds to unix minutes with int32 composite-key bounds.
    inline std::int32_t timestamp_ms_to_unix_minutes(std::int64_t timestamp_ms) noexcept {
        constexpr auto kMinMinutes = std::numeric_limits<std::int32_t>::min();
        constexpr auto kMaxMinutes = std::numeric_limits<std::int32_t>::max();
        const auto minutes = time_shield::ms_to_min<std::int64_t>(timestamp_ms);

        if (minutes <= static_cast<std::int64_t>(kMinMinutes)) return kMinMinutes;
        if (minutes >= static_cast<std::int64_t>(kMaxMinutes)) return kMaxMinutes;
        return static_cast<std::int32_t>(minutes);
    }

    /// \brief Extracts trade index from a composite key.
    inline std::uint32_t composite_key_index(std::uint64_t key) noexcept {
        return static_cast<std::uint32_t>(key & 0xFFFFFFFFu);
    }

    /// \brief Creates successful write result.
    inline TradeRecordDBWriteResult write_success(TradeRecord record) {
        TradeRecordDBWriteResult result;
        result.status = TradeRecordDBStatus::SUCCESS;
        result.record = std::move(record);
        return result;
    }

    /// \brief Creates failed write result.
    inline TradeRecordDBWriteResult write_error(TradeRecordDBStatus status, TradeRecord record, std::string message) {
        TradeRecordDBWriteResult result;
        result.status = status;
        result.record = std::move(record);
        result.message = std::move(message);
        return result;
    }

    /// \brief Creates failed read result.
    inline TradeRecordDBReadResult read_error(TradeRecordDBStatus status, std::string message) {
        TradeRecordDBReadResult result;
        result.status = status;
        result.message = std::move(message);
        return result;
    }

    /// \brief Creates failed list result.
    inline TradeRecordDBListResult list_error(TradeRecordDBStatus status, std::string message) {
        TradeRecordDBListResult result;
        result.status = status;
        result.message = std::move(message);
        return result;
    }

} // namespace optionx::storage::detail

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_DETAIL_HPP_INCLUDED
