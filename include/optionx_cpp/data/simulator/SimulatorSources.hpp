#pragma once
#ifndef OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_SOURCES_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_SOURCES_HPP_INCLUDED

/// \file SimulatorSources.hpp
/// \brief Source selection, price-side contract and immutable identity.

namespace optionx {

    /// \brief Stable SIM-3 source identity codes, independent of market enum ordinals.
    constexpr int simulator_price_code(MarketPriceType price) noexcept {
        switch (price) {
        case MarketPriceType::BID: return 0;
        case MarketPriceType::ASK: return 1;
        case MarketPriceType::MID: return 2;
        case MarketPriceType::REFERENCE: return 3;
        default: return -1;
        }
    }

enum class SimulatorSourcePolicy { PRIMARY_ONLY, FALLBACK_ON_SOURCE_FAILURE };
/// \brief Immutable host-declared source; only identity side/scale compatibility is supported.
struct SimulatorSourcePlanEntry {
    std::uint64_t provider_key = 0;
    std::string provider_symbol;
    MarketPriceType side = MarketPriceType::REFERENCE;
    std::uint32_t price_decimals = 5;
    std::uint32_t priority = 0;
    std::string compatibility_profile = "identity-v1";

    std::string source_key() const {
        std::string result;
        for (const auto& field : {std::to_string(provider_key), provider_symbol,
             std::to_string(simulator_price_code(side)), std::to_string(price_decimals), compatibility_profile})
            result += std::to_string(field.size()) + ":" + field;
        return result;
    }
};

struct SimulatorMarketDataConfig {
    market_data::MarketDataProviderId provider_key;
    std::string provider_symbol;
    std::string simulator_symbol;
    MarketPriceType price_side = MarketPriceType::REFERENCE;
    std::uint32_t price_decimals = 5;
    std::int64_t max_quote_age_ms = 0;
    std::optional<std::uint32_t> source_priority; ///< Present only for an explicitly configured plan.
    std::string compatibility_profile = "identity-v1";
};

/// \brief Host-assigned persistent identities; a new scenario requires a new run ID.
struct SimulatorIdentityScope {
    std::string instance_id;
    std::int64_t account_id = 0;
    std::string run_id;
};

} // namespace optionx

namespace optionx::platforms {

    using optionx::SimulatorSourcePolicy;
    using optionx::SimulatorSourcePlanEntry;
    using optionx::SimulatorMarketDataConfig;
    using optionx::SimulatorIdentityScope;

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_DATA_SIMULATOR_SIMULATOR_SOURCES_HPP_INCLUDED
