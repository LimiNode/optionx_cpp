#pragma once
#ifndef OPTIONX_HEADER_UTILS_TRADE_ID_HPP_INCLUDED
#define OPTIONX_HEADER_UTILS_TRADE_ID_HPP_INCLUDED

/// \file trade_id.hpp
/// \brief Thread-safe fallback for applications without a persistent ID provider.

#include <atomic>

namespace optionx::utils {

    using ::optionx::TradeId;
    inline constexpr TradeId kInvalidTradeId = 0;
    inline std::atomic<TradeId> g_trade_id_counter{1};

    /// \brief Returns a process-local ID, or zero permanently after the last ID.
    inline TradeId make_trade_id() noexcept {
        auto current = g_trade_id_counter.load(std::memory_order_relaxed);
        while (current != kInvalidTradeId) {
            if (g_trade_id_counter.compare_exchange_weak(
                    current, current + 1, std::memory_order_relaxed)) {
                return current;
            }
        }
        return kInvalidTradeId;
    }

} // namespace optionx::utils

#endif // OPTIONX_HEADER_UTILS_TRADE_ID_HPP_INCLUDED
