#pragma once
#ifndef OPTIONX_HEADER_TRADING_SYSTEM_DURABLE_NOTIFICATION_HPP_INCLUDED
#define OPTIONX_HEADER_TRADING_SYSTEM_DURABLE_NOTIFICATION_HPP_INCLUDED
/// \file DurableNotification.hpp
/// \brief Bounded immutable history notifications; not broker commands.
#include <mdbx_containers/Hash.hpp>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace optionx::trading_system {

inline constexpr std::size_t notification_max_bytes = 16 * 1024;
inline constexpr std::size_t notification_page_max_items = 64;
inline constexpr std::size_t notification_page_max_bytes = 1024 * 1024;

/// \struct ProjectionReceipt
/// \brief Target commit evidence. Caller attests that target record and receipt
/// were committed together; this value is not itself proof of a remote commit.
struct ProjectionReceipt {
    std::string source_namespace;
    std::string consumer_id;
    std::string notification_id;
    std::string envelope_bytes;
    std::string target_receipt_id;
    std::uint64_t target_revision = 0;
};

/// \struct DurableNotification
/// \brief Owned delivery snapshot; bytes are the immutable v1 canonical encoding.
struct DurableNotification {
    std::string notification_id;
    std::string consumer_id;
    std::string source_namespace;
    std::uint64_t sequence = 0;
    nlohmann::json document;
    std::string bytes;
};

namespace detail::notifications {
struct UnsupportedSchema : std::invalid_argument {
    UnsupportedSchema() : std::invalid_argument("unsupported notification schema") {}
};
inline std::string component(const std::string& value) {
    return std::to_string(value.size()) + ":" + value;
}
inline bool identifier(const std::string& value) {
    if (value.empty() || value.size() > 128 || value.find('\0') != std::string::npos) return false;
    try { (void)nlohmann::json(value).dump(); return true; } catch (...) { return false; }
}
inline bool exact_numbers(const nlohmann::json& value) {
    if (value.is_number_float() || value.is_binary() || value.is_discarded()) return false;
    if (value.is_array() || value.is_object())
        for (const auto& child : value) if (!exact_numbers(child)) return false;
    return true;
}
inline std::string digest(const std::string& value) {
    // Existing MDBX hasher is an integrity hint, never an equality/security proof.
    // Exact bytes are compared on duplicate apply and target ACK as well.
    return "xxh3-64/v1:" + std::to_string(mdbxc::XXH3Hasher{}(mdbxc::make_byte_view(value)));
}
inline std::string identity(const std::string& consumer, const std::string& type,
                            const std::string& key, std::uint64_t revision) {
    return component("optionx.ts.notification/v1") + component("1") + component(consumer) +
        component(type) + component(key) + component(std::to_string(revision));
}
// Compact lookup keys also support small-page MDBX environments. Hash matches
// never establish identity: stored full IDs/bytes are checked on every read.
inline std::string storage_key(const std::string& id) { return digest(id); }
inline std::string pending_prefix(const std::string& consumer) { return storage_key(consumer) + "/"; }
inline std::string pending_key(const std::string& consumer, std::uint64_t sequence) {
    const auto number = std::to_string(sequence);
    return pending_prefix(consumer) + std::string(20 - number.size(), '0') + number;
}
inline DurableNotification parse(const std::string& bytes) {
    if (bytes.size() > notification_max_bytes) throw std::invalid_argument("oversize notification");
    const auto d = nlohmann::json::parse(bytes);
    if (d.at("schema") != "optionx.ts.notification/v1" || d.at("envelope_version") != 1 ||
        d.at("payload_version") != 1) throw UnsupportedSchema{};
    const auto consumer = d.at("consumer_id").get<std::string>();
    const auto source = d.at("source_namespace").get<std::string>();
    const auto type = d.at("payload_type").get<std::string>();
    const auto key = d.at("canonical_event_key").get<std::string>();
    const auto event_type = d.at("canonical_event_type").get<std::string>();
    for (const auto* field : {"aggregate_revision", "canonical_event_id", "sequence", "payload_bytes"}) {
        const auto& number = d.at(field);
        if (!number.is_number_integer() ||
            (!number.is_number_unsigned() && number.get<std::int64_t>() < 0))
            throw std::invalid_argument("invalid notification numeric field");
    }
    const auto id = identity(consumer, event_type, key, d.at("aggregate_revision").get<std::uint64_t>());
    const auto payload = d.at("payload").dump();
    if (!identifier(consumer) || !identifier(source) || !identifier(key) || !identifier(event_type) ||
        (type != "PHYSICAL_SETTLEMENT_CONFIRMED" && type != "EXECUTION_GROUP_COMPLETED") ||
        !exact_numbers(d) || d.at("notification_id") != id ||
        d.at("payload_bytes") != payload.size() || d.at("payload_digest") != digest(payload) ||
        d.at("canonical_event_id").get<std::uint64_t>() == 0 ||
        d.at("sequence").get<std::uint64_t>() == 0 || bytes != d.dump())
        throw std::invalid_argument("invalid notification evidence");
    if (type == "PHYSICAL_SETTLEMENT_CONFIRMED") {
        const auto& facts = d.at("payload");
        const auto physical_id = trade_id_detail::read(facts.at("physical_trade").at("trade_id"));
        if (physical_id != trade_id_detail::read(facts.at("settlement").at("settlement").at("trade_id")))
            throw std::invalid_argument("notification physical trade_id mismatch");
    }
    return {id, consumer, source, d.at("sequence"), d, bytes};
}
inline nlohmann::json receipt_json(const ProjectionReceipt& r) {
    return {{"source_namespace", r.source_namespace}, {"consumer_id", r.consumer_id},
        {"notification_id", r.notification_id}, {"envelope_bytes", r.envelope_bytes},
        {"target_receipt_id", r.target_receipt_id}, {"target_revision", r.target_revision}};
}
} // namespace detail::notifications
} // namespace optionx::trading_system
#endif
