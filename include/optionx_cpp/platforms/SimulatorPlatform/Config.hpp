#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_CONFIG_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_CONFIG_HPP_INCLUDED

/// \file Config.hpp
/// \brief Credential-free platform configuration for a simulated account.

namespace optionx::platforms::simulator {

    /// \class Config
    /// \brief Named settings accepted by an offline platform without an auth callback.
    struct Config final : IPlatformConfig {
        SimulatorIdentityScope identity;
        SimulatorAccountConfig account;
        SimulatorExecutionConfig execution;
        SimulatorPolicy policy;
        std::vector<SimulatorMarketDataConfig> sources; ///< Optional host Router binding settings.

        PlatformType platform_type() const noexcept override { return PlatformType::SIMULATOR; }
    };

} // namespace optionx::platforms::simulator

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_CONFIG_HPP_INCLUDED
