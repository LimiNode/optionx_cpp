#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_FILTER_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_FILTER_HPP_INCLUDED

/// \file TradeRecordFilter.hpp
/// \brief Defines flat, composable field predicates for local trade history.

#include <vector>
#include <cstdint>
#include <optional>
#include <string>

#include "enums.hpp"

namespace optionx {

    /// \class TradeRecordFilter
    /// \brief AND across dimensions; an empty positive list allows all, exclusions win.
    class TradeRecordFilter {
    public:
        std::vector<PlatformType> platform_types;
        std::vector<PlatformType> excluded_platform_types;
        std::vector<AccountType> account_types;
        std::vector<AccountType> excluded_account_types;
        std::vector<CurrencyType> trade_currencies; ///< TradeRecord::currency, not account currency.
        std::vector<CurrencyType> excluded_trade_currencies;
        std::vector<OptionType> option_types;
        std::vector<OptionType> excluded_option_types;
        std::vector<OrderType> order_types;
        std::vector<OrderType> excluded_order_types;
        std::vector<TradeState> trade_states;
        std::vector<TradeState> excluded_trade_states;
        std::vector<TradeErrorCode> error_codes;
        std::vector<TradeErrorCode> excluded_error_codes;

        std::vector<std::string> symbols;
        std::vector<std::string> excluded_symbols;
        std::vector<std::string> signal_names;
        std::vector<std::string> excluded_signal_names;
        std::vector<std::string> user_data;
        std::vector<std::string> excluded_user_data;
        std::vector<std::string> mm_group_names;
        std::vector<std::string> excluded_mm_group_names;

        std::vector<std::int64_t> account_ids;
        std::vector<std::int64_t> excluded_account_ids;
        std::vector<std::int64_t> option_ids;
        std::vector<std::int64_t> excluded_option_ids;
        std::vector<TradeId> trade_ids;
        std::vector<TradeId> excluded_trade_ids;
        std::vector<SignalId> signal_ids;
        std::vector<SignalId> excluded_signal_ids;
        std::vector<std::int64_t> unique_ids;
        std::vector<std::int64_t> excluded_unique_ids;

        std::vector<std::uint32_t> durations;
        std::vector<std::uint32_t> excluded_durations;
        std::vector<std::int32_t> mm_steps;
        std::vector<std::int32_t> excluded_mm_steps;

        std::vector<std::uint32_t> hours;
        std::vector<std::uint32_t> excluded_hours;
        std::vector<std::uint32_t> weekdays;
        std::vector<std::uint32_t> excluded_weekdays;
        std::vector<std::uint32_t> month_days;
        std::vector<std::uint32_t> excluded_month_days;
        std::vector<std::uint32_t> months;
        std::vector<std::uint32_t> excluded_months;

        std::int64_t start_second_of_day = 0;   ///< Range start in seconds from midnight (0..86399).
        std::int64_t stop_second_of_day = 0;    ///< Range end in seconds from midnight (0..86399).
        bool use_second_of_day = false;         ///< Enable time-of-day filtering.

        std::optional<double> min_amount;  ///< Minimum trade amount, if set.
        std::optional<double> max_amount;  ///< Maximum trade amount, if set.
        std::optional<double> min_payout;  ///< Minimum payout ratio, if set.
        std::optional<double> max_payout;  ///< Maximum payout ratio, if set.
        std::optional<double> min_profit;  ///< Minimum trade profit, if set.
        std::optional<double> max_profit;  ///< Maximum trade profit, if set.
        std::optional<double> min_balance; ///< Minimum close-equivalent balance, if set.
        std::optional<double> max_balance; ///< Maximum close-equivalent balance, if set.

        std::optional<std::int64_t> min_ping;  ///< Minimum request ping in milliseconds, if set.
        std::optional<std::int64_t> max_ping;  ///< Maximum request ping in milliseconds, if set.
        std::optional<std::int64_t> min_delay; ///< Minimum request delay in milliseconds, if set.
        std::optional<std::int64_t> max_delay; ///< Maximum request delay in milliseconds, if set.

        bool only_terminal = false;      ///< Match only terminal trade states.
        bool only_non_terminal = false;  ///< Match only non-terminal trade states.

        bool only_first_mm_step = false; ///< Match only records with mm_step == 0.
        bool only_last_in_group = false; ///< Match the final physical record of a group.
    };

    /// \brief Matches a second-of-day value against a range that may cross midnight.
    /// \param second Second of day (0..86399).
    /// \param start Range start (0..86399).
    /// \param stop Range end (0..86399).
    /// \return True if the second falls within the range.
    inline bool match_second_of_day(
            std::int64_t second,
            std::int64_t start,
            std::int64_t stop) noexcept {
        if (start == stop) {
            return true;
        }
        if (start < stop) {
            return second >= start && second <= stop;
        }
        // Range crosses midnight: e.g. 22:00..02:00
        return second >= start || second <= stop;
    }

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_FILTER_HPP_INCLUDED
