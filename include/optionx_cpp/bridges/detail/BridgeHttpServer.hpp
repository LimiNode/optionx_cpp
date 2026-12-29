#pragma once
#ifndef OPTIONX_HEADER_BRIDGES_DETAIL_BRIDGE_HTTP_SERVER_HPP_INCLUDED
#define OPTIONX_HEADER_BRIDGES_DETAIL_BRIDGE_HTTP_SERVER_HPP_INCLUDED

/// \file BridgeHttpServer.hpp
/// \brief Shared bind address handling for SimpleWeb bridge listeners.

#include <server_http.hpp>
#include <string>

namespace optionx::bridges::detail {

    /// \brief Returns a numeric listener address, or an empty string on parse failure.
    inline std::string bridge_bind_address(const std::string& value) {
        if (SimpleWeb::case_insensitive_equal(value, "localhost")) return "127.0.0.1";
        if (value == "[::1]") return "::1";
        if (value.find('\0') != std::string::npos) return {};

        // The one-argument SimpleWeb helper discards parse errors. Never pass
        // an invalid address to the listener as an unspecified interface.
        SimpleWeb::error_code ec;
        SimpleWeb::make_address(value, ec);
        return ec ? std::string{} : value;
    }

} // namespace optionx::bridges::detail

#endif // OPTIONX_HEADER_BRIDGES_DETAIL_BRIDGE_HTTP_SERVER_HPP_INCLUDED
