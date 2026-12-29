#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_ID_JSON_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_ID_JSON_HPP_INCLUDED

/// \file TradeIdJson.hpp
/// \brief Exact physical identity checks for trading DTOs and durable facts.

namespace optionx::trade_id_detail {

    // Test the JSON token before get<TradeId> can wrap negatives or truncate
    // fractions. The JSON parser stores integer literals above UINT64_MAX as floats.
    template<class Json>
    TradeId read(const Json& value, bool allow_unassigned = false) {
        if (!value.is_number_integer() ||
            (!value.is_number_unsigned() && value.template get<std::int64_t>() < 0)) {
            throw Json::type_error::create(302, "trade_id must be an unsigned integer", &value);
        }
        const auto id = value.template get<TradeId>();
        if (!allow_unassigned && id == 0) {
            throw Json::type_error::create(302, "physical trade_id must be positive", &value);
        }
        return id;
    }

    template<class Json>
    void validate_scalar(const Json& document) {
        read(document.at("trade_id"), true);
    }

    template<class Json>
    void validate_links(const Json& document) {
        const auto& links = document.at("trade_ids");
        if (!links.is_array()) {
            throw Json::type_error::create(302, "trade_ids must be an array", &links);
        }
        for (const auto& value : links) read(value);
    }

} // namespace optionx::trade_id_detail

// Keep a single list of wire fields. Validate before the first get_to,
// including when a caller deserializes into an existing request with callbacks.
#define OPTIONX_DEFINE_TRADE_ID_JSON(Type, validate, ...) \
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_ONLY_SERIALIZE(Type, __VA_ARGS__) \
    template<class Json> \
    friend void from_json(const Json& nlohmann_json_j, Type& nlohmann_json_t) { \
        trade_id_detail::validate(nlohmann_json_j); \
        NLOHMANN_JSON_EXPAND(NLOHMANN_JSON_PASTE(NLOHMANN_JSON_FROM, __VA_ARGS__)) \
    }

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_ID_JSON_HPP_INCLUDED
