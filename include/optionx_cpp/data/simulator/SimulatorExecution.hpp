#pragma once
#ifndef OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_EXECUTION_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_EXECUTION_HPP_INCLUDED

/// \file SimulatorExecution.hpp
/// \brief Quote evidence, execution settings and integer ledger snapshots.

namespace optionx {

    /// \brief Legacy name. LAST is not a simulator reference quote.
    using SimulatorPriceSide = MarketPriceType;

    /// \brief Immutable fixture input: positive fixed-scale prices, Unix UTC milliseconds.
    struct SimulatorTick {
        std::string symbol;
        std::int64_t timestamp_ms = 0;
        std::int64_t price_units = 0;
        std::size_t observation_id = 0; ///< Fixture order or explicit replay identity; zero allocates locally.
        std::int64_t received_ms = 0; ///< Simulator owner observation time; fixtures use zero.
        std::uint64_t provider_key = 0;
        std::uint64_t provider_instance = 0;
        std::uint64_t source_generation = 0;
        std::uint64_t provider_received_ms = 0; ///< Provider metadata, not the decision clock.
        std::uint32_t price_decimals = 0;
        MarketPriceType price_side = MarketPriceType::REFERENCE;
        std::string source_key;
        std::string subscription_identity;
        std::uint64_t ready_epoch = 0;
        std::string provider_symbol;
        std::string compatibility_profile;
        std::uint32_t selection_policy_version = 0;
        std::string selection_policy;
        std::vector<std::string> source_plan;
        std::vector<std::uint32_t> source_priorities;
        std::vector<std::string> rejected_sources; ///< Ordered source key + named failure reason.
    };

    /// \brief Economic price time and owner receive cutoff are deliberately independent.
    struct SimulatorQuoteRequest {
        std::string symbol;
        std::int64_t price_time_ms = 0;
        std::int64_t receive_cutoff_ms = 0;
        std::optional<SimulatorTick> opening_quote;
    };

    /// \brief All balances/stakes are integer units of 10^-money_decimals account currency.
    struct SimulatorAccountConfig {
        std::string account_id;
        CurrencyType currency = CurrencyType::USD;
        std::uint32_t money_decimals = 2;
        std::int64_t initial_balance_minor = 0;
    };

    /// \brief Explicit timing/freshness and lifetime record budget; no eviction or auto-retry.
    struct SimulatorExecutionConfig {
        std::int64_t open_delay_ms = 0;
        std::int64_t response_delay_ms = 0;
        std::int64_t max_quote_age_ms = 0;
        std::size_t max_records = 4096;
        std::int64_t bounded_wait_ms = 0; ///< Collect expiry evidence until this finite offset.
    };

    /// \brief Queue acceptance does not imply admission, reservation or opening.
    struct SimulatorOrder {
        std::string symbol;
        OrderType direction = OrderType::UNKNOWN;
        std::int64_t stake_minor = 0;
        std::uint32_t duration_seconds = 0;
    };

    /// \brief Core-only lifecycle facts; UNRESOLVED still owns an opened active slot.
    enum class SimulatorTradePhase { QUEUED, PENDING, OPEN, UNRESOLVED, SETTLED, FAILED_OPEN, CANCELED };
    /// \brief Why no eligible execution quote or economic result could be established.
    enum class SimulatorUnresolvedReason { NONE, MISSING_QUOTE, STALE_QUOTE, SHUTDOWN, INCOMPATIBLE_SOURCE };

    /// \brief Read-only copy of account projections; unresolved trades remain open exposure.
    struct SimulatorAccountSnapshot {
        SimulatorAccountConfig config;
        std::int64_t balance_minor = 0;
        std::int64_t available_minor = 0;
        std::int64_t reserved_minor = 0;
        std::int64_t exposure_minor = 0;
        std::size_t pending_trades = 0;
        std::size_t open_trades = 0;
    };

    /// \brief Integer result/query DTO. A virtual ID is never a real broker identity.
    struct SimulatorTrade {
        std::uint64_t command_id = 0;
        std::string virtual_trade_id; ///< Empty until reservation succeeds.
        std::string account_id;
        CurrencyType currency = CurrencyType::UNKNOWN;
        SimulatorOrder order;
        SimulatorTradePhase phase = SimulatorTradePhase::QUEUED;
        TradeState outcome = TradeState::UNKNOWN;
        TradeErrorCode error = TradeErrorCode::SUCCESS;
        SimulatorUnresolvedReason unresolved_reason = SimulatorUnresolvedReason::NONE;
        std::int64_t received_ms = 0;
        std::optional<std::int64_t> admitted_ms;
        std::optional<std::int64_t> open_ms;
        std::optional<std::int64_t> expiry_ms;
        std::optional<std::int64_t> settlement_ms;
        std::optional<std::int64_t> callback_ms;
        std::uint32_t policy_version = 0;
        std::optional<std::int64_t> payout_ppm;
        std::vector<std::string> applied_rule_ids;
        std::optional<SimulatorTick> open_quote;
        std::optional<SimulatorTick> close_quote;
        std::optional<std::int64_t> net_profit_minor; ///< Authoritative net P&L, not total return.
        std::optional<std::int64_t> wait_deadline_ms;
        std::optional<std::int64_t> finalization_ms;
    };

} // namespace optionx

namespace optionx::platforms {

    using optionx::SimulatorPriceSide;
    using optionx::SimulatorTick;
    using optionx::SimulatorQuoteRequest;
    using optionx::SimulatorAccountConfig;
    using optionx::SimulatorExecutionConfig;
    using optionx::SimulatorOrder;
    using optionx::SimulatorTradePhase;
    using optionx::SimulatorUnresolvedReason;
    using optionx::SimulatorAccountSnapshot;
    using optionx::SimulatorTrade;

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_EXECUTION_HPP_INCLUDED
