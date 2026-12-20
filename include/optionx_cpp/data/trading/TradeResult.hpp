#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_RESULT_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_RESULT_HPP_INCLUDED

/// \file TradeResult.hpp
/// \brief Contains the TradeResult class representing the result of a trade request.

#include <cstdint>
#include <string>
#include <memory>

#include "SpreadPack.hpp"

namespace optionx {

    /// \class TradeResult
    /// \brief Represents the result of a trade request, including details on trade execution and outcome.
    class TradeResult {
    public:
        // Unique identifier for the trade
        TradeId trade_id = 0; ///< Persistent trade ID copied from TradeRequest and used by TradeRecordDB.

        // Trade execution metadata
        TradeErrorCode error_code = TradeErrorCode::SUCCESS;   ///< Error code for the trade result
        std::string error_desc;                                ///< Human-readable error description

        // Trade identification
        std::string option_hash;    ///< Unique broker-side order identifier
        int64_t option_id = 0;      ///< Numeric broker-side order ID

        // Financial parameters
        double amount = 0.0;        ///< Total investment amount
        double payout = 0.0;        ///< Payout ratio (0.0-1.0)
        double profit = 0.0;        ///< Calculated profit/loss
        double balance = 0.0;       ///< Latest known account balance snapshot.
        double open_balance = 0.0;  ///< Account balance before opening the trade.
        double close_balance = 0.0; ///< Known or estimated close-equivalent balance.
        std::uint8_t balance_flags = 0; ///< Presence flags for balance snapshots.
        static constexpr std::uint8_t BALANCE_FLAG_HAS_BALANCE = 0x01;
        static constexpr std::uint8_t BALANCE_FLAG_HAS_OPEN_BALANCE = 0x02;
        static constexpr std::uint8_t BALANCE_FLAG_HAS_CLOSE_BALANCE = 0x04;

        // Price information
        double open_price = 0.0;    ///< Entry price at position opening
        double close_price = 0.0;   ///< Exit price at position closing

        // Timing parameters (milliseconds)
        int64_t delay = 0;          ///< Order processing delay
        int64_t ping = 0;           ///< Network latency measurement
        int64_t place_date = 0;     ///< Order creation timestamp
        int64_t send_date = 0;      ///< Order transmission timestamp
        int64_t open_date = 0;      ///< Position opening timestamp
        int64_t close_date = 0;     ///< Position closing timestamp

        // State information
        TradeState trade_state = TradeState::UNKNOWN;  ///< Current trade lifecycle state
        TradeState live_state = TradeState::UNKNOWN;   ///< Real-time market state

        // Account context
        AccountType  account_type  = AccountType::UNKNOWN;  ///< Trading account type
        CurrencyType currency      = CurrencyType::UNKNOWN;	///< Account currency type
        PlatformType platform_type = PlatformType::UNKNOWN; ///< API protocol version

        // Spread
        SpreadPack spread;                                     ///< Packed open/close spread data

        /// \brief Returns true when balance contains an explicit latest snapshot.
        bool has_balance() const noexcept {
            return (balance_flags & BALANCE_FLAG_HAS_BALANCE) != 0;
        }

        /// \brief Returns true when open_balance contains an explicit snapshot.
        bool has_open_balance() const noexcept {
            return (balance_flags & BALANCE_FLAG_HAS_OPEN_BALANCE) != 0;
        }

        /// \brief Returns true when close_balance contains an explicit close-equivalent value.
        bool has_close_balance() const noexcept {
            return (balance_flags & BALANCE_FLAG_HAS_CLOSE_BALANCE) != 0;
        }

        /// \brief Stores the latest known account balance snapshot.
        void set_balance(double value) noexcept {
            balance = value;
            balance_flags |= BALANCE_FLAG_HAS_BALANCE;
        }

        /// \brief Stores the account balance before opening the trade.
        void set_open_balance(double value) noexcept {
            open_balance = value;
            balance_flags |= BALANCE_FLAG_HAS_OPEN_BALANCE;
        }

        /// \brief Stores the known or estimated close-equivalent balance.
        void set_close_balance(double value) noexcept {
            close_balance = value;
            balance_flags |= BALANCE_FLAG_HAS_CLOSE_BALANCE;
        }

        /// \brief Creates a unique pointer to a copy of this TradeResult
        virtual std::unique_ptr<TradeResult> clone_unique() const {
            return std::make_unique<TradeResult>(*this);
        }

        /// \brief Creates a shared pointer to a copy of this TradeResult
        virtual std::shared_ptr<TradeResult> clone_shared() const {
            return std::make_shared<TradeResult>(*this);
        }

        virtual ~TradeResult() = default;

        // JSON serialization/deserialization
        OPTIONX_DEFINE_TRADE_ID_JSON(
            TradeResult, validate_scalar,
            trade_id,
            error_code,
            error_desc,
            option_hash,
            option_id,
            amount,
            payout,
            profit,
            balance,
            open_balance,
            close_balance,
            balance_flags,
            open_price,
            close_price,
            delay,
            ping,
            place_date,
            send_date,
            open_date,
            close_date,
            trade_state,
            live_state,
            account_type,
            currency,
            platform_type,
            spread.raw,
            spread.digits
        )
    };

    /// \brief Alias for a unique pointer to TradeResult
    using trade_result_t = std::unique_ptr<TradeResult>;

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_RESULT_HPP_INCLUDED
