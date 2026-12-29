#pragma once
#ifndef OPTIONX_HEADER_DATA_I_PLATFORM_CONFIG_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_I_PLATFORM_CONFIG_HPP_INCLUDED

/// \file IPlatformConfig.hpp
/// \brief Platform configuration independent of optional broker authentication.

namespace optionx {

    /// \class IPlatformConfig
    /// \brief Identifies the platform family that can accept an endpoint configuration.
    class IPlatformConfig : public IEndpointConfig {
    public:
        /// \brief Target implementation, not a configured account identifier.
        virtual PlatformType platform_type() const = 0;
    };

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_I_PLATFORM_CONFIG_HPP_INCLUDED
