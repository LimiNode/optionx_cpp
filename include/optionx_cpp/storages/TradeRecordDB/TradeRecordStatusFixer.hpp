#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_STATUS_FIXER_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_STATUS_FIXER_HPP_INCLUDED

/// \file TradeRecordStatusFixer.hpp
/// \brief In-memory correction of stale trade statuses.

#include <vector>
#include <cstdint>
#include <functional>
#include <algorithm>
#include <limits>

#include <optionx_cpp/data/trading.hpp>

namespace optionx::storage {

    /// \class TradeRecordStatusFixer
    /// \brief Corrects statuses of trades that appear stuck in non-terminal states.
    ///
    /// Projects copies only. Never writes back to the DB.
    class TradeRecordStatusFixer {
    public:
        /// \brief Callback type for attempting to resolve a stuck trade via external logic.
        /// \param record The stale trade record.
        /// \return A TradeResult that can be merged into the record, or an empty/invalid result if resolution failed.
        using resolve_callback_t = std::function<optionx::TradeResult(const optionx::TradeRecord&)>;

        /// \brief Fixes stale statuses in a vector of records without an external resolver.
        /// \param records Records to inspect and modify in place.
        /// \param wait_status_ms Maximum time to wait for a trade to reach terminal state.
        static void fix_stale_statuses(
                std::vector<optionx::TradeRecord>& records,
                std::int64_t wait_status_ms) {
            fix_stale_statuses(records, wait_status_ms, nullptr);
        }

        /// \brief Fixes stale statuses with an optional external resolver callback.
        /// \param records Records to inspect and modify in place.
        /// \param wait_status_ms Maximum time to wait for a trade to reach terminal state.
        /// \param callback Optional callback to attempt resolving the result of a stale trade.
        static void fix_stale_statuses(
                std::vector<optionx::TradeRecord>& records,
                std::int64_t wait_status_ms,
                resolve_callback_t callback) {
            if (records.empty()) return;

            // 1. Determine the maximum close_date among terminal trades.
            std::int64_t max_close_date = 0;
            for (const auto& rec : records) {
                if (optionx::is_terminal_trade_state(rec.trade_state) && rec.close_date > max_close_date) {
                    max_close_date = rec.close_date;
                }
            }
            if (max_close_date == 0) return;

            const auto stale_border = max_close_date - std::max<std::int64_t>(0, wait_status_ms);
            if (stale_border <= 0) return;

            for (auto& rec : records) {
                if (!is_stale(rec, stale_border)) continue;

                // Attempt callback resolution before forcing CHECK_ERROR.
                bool resolved = false;
                if (callback) {
                    const auto result = callback(rec);
                    if (result.trade_state != optionx::TradeState::UNKNOWN) {
                        resolved = try_merge_result(rec, result);
                    }
                }

                if (!resolved) {
                    rec.trade_state = optionx::TradeState::CHECK_ERROR;
                }
            }
        }

        /// \brief Anchor on time and non-state filters, not on the projected state.
        static TradeRecordSelection population(TradeRecordSelection selection) {
            selection.filter.trade_states.clear();
            selection.filter.excluded_trade_states.clear();
            selection.filter.only_terminal = false;
            selection.filter.only_non_terminal = false;
            return selection;
        }

        static std::int64_t border(const TradeRecordSelection& selection, std::int64_t latest) noexcept {
            if (!selection.fix_stale_status) return 0;
            const auto max_wait = (std::numeric_limits<std::int64_t>::max)() / 1000;
            return latest - (std::min)(selection.wait_status_sec, max_wait) * 1000;
        }

        /// \brief Shared status projection rule for vectors and MDBX snapshots.
        static bool is_stale(const TradeRecord& rec, std::int64_t stale_border) noexcept {
            if (stale_border <= 0 ||
                (rec.trade_state != TradeState::OPEN_SUCCESS &&
                 rec.trade_state != TradeState::IN_PROGRESS &&
                 rec.trade_state != TradeState::WAITING_CLOSE)) return false;
            if (rec.option_type == OptionType::CLASSIC && rec.close_date > 0) {
                return rec.close_date < stale_border;
            }
            return (rec.close_date > 0 && rec.close_date < stale_border) ||
                   (rec.open_date > 0 && rec.duration > 0 &&
                    static_cast<std::int64_t>(rec.duration) * 1000 < stale_border - rec.open_date);
        }

    private:
        /// \brief Selectively merges a resolved TradeResult into a TradeRecord.
        /// \param record Record to update.
        /// \param result Resolved result.
        /// \return True if any field was actually updated.
        static bool try_merge_result(optionx::TradeRecord& record, const optionx::TradeResult& result) {
            return record.merge_result_patch(result);
        }
    };

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_STATUS_FIXER_HPP_INCLUDED
