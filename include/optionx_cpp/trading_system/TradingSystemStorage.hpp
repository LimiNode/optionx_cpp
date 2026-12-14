#pragma once
#ifndef OPTIONX_HEADER_TRADING_SYSTEM_STORAGE_HPP_INCLUDED
#define OPTIONX_HEADER_TRADING_SYSTEM_STORAGE_HPP_INCLUDED

/// \file TradingSystemStorage.hpp
/// \brief Shared MDBX storage and atomic local transitions for Batch 5B.

#include "RiskAdmission.hpp"
#include "SeriesProgression.hpp"
#include "DurableNotification.hpp"

#include <mdbx_containers/KeyValueTable.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace optionx::trading_system {

namespace detail { class RecoveryDiscoveryIndex; }
struct RecoveryDiscoveryQuery;
struct RecoveryDiscoveryPage;

inline constexpr std::uint32_t trading_storage_schema_version = 1;
/// \brief Reserved high-bit namespace for externally assigned settlement IDs.
inline constexpr std::uint64_t external_settlement_namespace_bit =
    std::uint64_t{1} << 63;

enum class StorageResultKind {
    APPLIED,
    DUPLICATE,
    CONFLICT,
    REVISION_CONFLICT,
    NOT_FOUND,
    INVALID_STATE,
    INVALID_ARGUMENT,
    UNSUPPORTED_SCHEMA,
    PENDING_VALUATION,
    STORAGE_ERROR
};

inline const char* to_string(StorageResultKind value) noexcept {
    switch (value) {
        case StorageResultKind::APPLIED: return "APPLIED";
        case StorageResultKind::DUPLICATE: return "DUPLICATE";
        case StorageResultKind::CONFLICT: return "CONFLICT";
        case StorageResultKind::REVISION_CONFLICT: return "REVISION_CONFLICT";
        case StorageResultKind::NOT_FOUND: return "NOT_FOUND";
        case StorageResultKind::INVALID_STATE: return "INVALID_STATE";
        case StorageResultKind::INVALID_ARGUMENT: return "INVALID_ARGUMENT";
        case StorageResultKind::UNSUPPORTED_SCHEMA: return "UNSUPPORTED_SCHEMA";
        case StorageResultKind::PENDING_VALUATION: return "PENDING_VALUATION";
        case StorageResultKind::STORAGE_ERROR: return "STORAGE_ERROR";
    }
    return "STORAGE_ERROR";
}

struct StorageResult {
    StorageResultKind kind = StorageResultKind::INVALID_STATE;
    std::string message;

    bool succeeded() const noexcept {
        return kind == StorageResultKind::APPLIED || kind == StorageResultKind::DUPLICATE;
    }
};

struct SequenceResult {
    StorageResultKind kind = StorageResultKind::INVALID_STATE;
    std::uint64_t value = 0;
    std::string message;
};

template <class T>
struct StorageReadResult {
    StorageResultKind kind = StorageResultKind::INVALID_STATE;
    std::optional<T> value;
    std::string message;

    bool found() const noexcept {
        return kind == StorageResultKind::APPLIED && value.has_value();
    }
};

template <class T>
struct StorageCollectionResult {
    StorageResultKind kind = StorageResultKind::INVALID_STATE;
    std::vector<T> values;
    std::string message;

    bool succeeded() const noexcept {
        return kind == StorageResultKind::APPLIED;
    }
};

/// \brief Immutable valuation evidence retained with a converted decision.
struct ValuationFact {
    CurrencyType source = CurrencyType::UNKNOWN;
    CurrencyType target = CurrencyType::UNKNOWN;
    std::int64_t rate_numerator = 0;
    std::int64_t rate_denominator = 1;
    std::int64_t observed_at_ms = 0;
    std::string provider;
    std::string snapshot_id;
    std::string rounding_rule = "EXACT_FIXED_POINT";
    bool fresh = true;
    std::uint8_t precision = 0;

    bool valid() const noexcept {
        return source != CurrencyType::UNKNOWN && target != CurrencyType::UNKNOWN &&
               rate_numerator > 0 && rate_denominator > 0 && !snapshot_id.empty() &&
               !rounding_rule.empty();
    }
};

struct JournalEvent {
    std::uint64_t event_id = 0;
    std::string event_type;
    std::string aggregate_id;
    std::uint64_t state_revision = 0;
    std::uint32_t schema_version = trading_storage_schema_version;
    std::string idempotency_key;
    std::int64_t occurred_at_ms = 0;
    nlohmann::json payload = nlohmann::json::object();
};

struct RosterMemberRecord {
    std::uint64_t trade_id = 0;
    std::uint64_t account_id = 0;
    std::uint64_t risk_scope_id = 0;
    MoneyAmount stake;

    bool valid() const noexcept {
        return trade_id != 0 && account_id != 0 && risk_scope_id != 0 &&
               stake.valid_metadata() && stake.units > 0;
    }
};

/// \brief Immutable pre-submission ownership of one reservation by one trade.
struct RosterReservationBinding {
    std::uint64_t trade_id = 0;
    std::uint64_t reservation_id = 0;
    std::uint64_t risk_scope_id = 0;
    MoneyAmount stake;
    MoneyAmount potential_risk;
    std::string idempotency_key;

    bool valid() const noexcept {
        return trade_id != 0 && reservation_id != 0 && risk_scope_id != 0 &&
               stake.valid_metadata() && stake.units > 0 &&
               potential_risk.valid_metadata() && potential_risk.units > 0 &&
               stake.currency == potential_risk.currency &&
               stake.precision == potential_risk.precision &&
               !idempotency_key.empty();
    }
};

/// \brief Immutable physical roster committed before an external submission.
struct ExecutionRosterRecord {
    ExecutionGroupId group_id = 0;
    IntentId intent_id = 0;
    std::uint32_t expected_members = 0;
    std::vector<RosterMemberRecord> members;
    std::vector<RosterReservationBinding> reservation_bindings;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        if (group_id == 0 || intent_id == 0 || expected_members == 0 ||
            members.size() != expected_members ||
            reservation_bindings.size() != members.size()) return false;
        std::set<std::uint64_t> trade_ids;
        for (const auto& member : members) {
            if (!member.valid() || !trade_ids.insert(member.trade_id).second) return false;
        }
        std::set<std::uint64_t> bound_trades;
        std::set<std::uint64_t> reservation_ids;
        for (const auto& binding : reservation_bindings) {
            const auto member = std::find_if(
                members.begin(), members.end(),
                [&binding](const RosterMemberRecord& value) {
                    return value.trade_id == binding.trade_id;
                });
            if (!binding.valid() || member == members.end() ||
                binding.risk_scope_id != member->risk_scope_id ||
                binding.stake.units != member->stake.units ||
                binding.stake.precision != member->stake.precision ||
                binding.stake.currency != member->stake.currency ||
                !trade_ids.count(binding.trade_id) ||
                !bound_trades.insert(binding.trade_id).second ||
                !reservation_ids.insert(binding.reservation_id).second) return false;
        }
        return bound_trades.size() == members.size();
    }
};

struct ReservationRecord {
    std::uint64_t reservation_id = 0;
    std::uint64_t risk_scope_id = 0;
    RiskScopeKind risk_scope_kind = RiskScopeKind::ACCOUNT;
    IntentId intent_id = 0;
    ExecutionGroupIdentity execution_group;
    ExecutionCardinality cardinality = ExecutionCardinality::ZERO_OR_ONE;
    MoneyAmount stake;
    RiskReservationState state = RiskReservationState::RESERVED;
    std::uint64_t state_revision = 0;
    std::uint64_t account_revision = 0;
    MoneyAmount potential_risk;
    std::string idempotency_key;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        const bool valid_scope_kind = risk_scope_kind == RiskScopeKind::ACCOUNT ||
                                      risk_scope_kind == RiskScopeKind::STRATEGY ||
                                      risk_scope_kind == RiskScopeKind::GROUP;
        const bool valid_state = state == RiskReservationState::RESERVED ||
                                 state == RiskReservationState::SUBMITTED ||
                                 state == RiskReservationState::EXECUTION_UNKNOWN ||
                                 state == RiskReservationState::RELEASED ||
                                 state == RiskReservationState::SETTLED;
        return reservation_id != 0 && risk_scope_id != 0 && valid_scope_kind && intent_id != 0 &&
               execution_group.valid_for(cardinality) && stake.valid_metadata() &&
               stake.units > 0 && potential_risk.valid_metadata() &&
               potential_risk.units > 0 && stake.currency == potential_risk.currency &&
               stake.precision == potential_risk.precision && valid_state &&
               !idempotency_key.empty();
    }

    RiskReservation to_risk_reservation() const {
        return {reservation_id, {risk_scope_kind, risk_scope_id}, intent_id,
                execution_group, cardinality, idempotency_key, stake, potential_risk,
                state, account_revision};
    }
};

struct PhysicalTradeRecord {
    std::uint64_t trade_id = 0;
    IntentId intent_id = 0;
    ExecutionGroupId group_id = 0;
    std::uint64_t account_id = 0;
    std::uint64_t risk_scope_id = 0;
    std::string lifecycle_state;
    std::string broker_trade_id;
    std::uint64_t state_revision = 0;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        return trade_id != 0 && intent_id != 0 && group_id != 0 && account_id != 0 &&
               risk_scope_id != 0 && !lifecycle_state.empty();
    }
};

/// \brief Durable account identity binding without credentials or transport state.
struct AccountIdentityRecord {
    std::uint64_t account_id = 0;
    std::string platform_type;
    std::string external_identity;
    std::string realm;
    std::uint64_t canonical_account_id = 0;
    std::uint64_t risk_scope_id = 0;
    std::uint64_t identity_revision = 0;
    bool active = true;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        return account_id != 0 && canonical_account_id != 0 && risk_scope_id != 0 &&
               !platform_type.empty() && schema_version == trading_storage_schema_version &&
               (external_identity.empty() || !realm.empty());
    }
};

enum class RiskScopeGateState { READY, BLOCKED };

/// \brief Durable fail-closed gate for an unresolved account/scope conflict.
struct RiskScopeGateRecord {
    std::uint64_t risk_scope_id = 0;
    std::uint64_t related_scope_id = 0;
    RiskScopeGateState state = RiskScopeGateState::READY;
    std::string conflict_id;
    std::uint64_t state_revision = 0;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        return risk_scope_id != 0 && state == RiskScopeGateState::BLOCKED &&
               related_scope_id != 0 && !conflict_id.empty();
    }
};

struct SettlementRecord {
    TradeSettlement settlement;
    MoneyAmount native_profit;
    std::optional<ValuationFact> valuation;
    bool logical_outcome_ready = true;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        return settlement.valid() && native_profit.valid_metadata() &&
               (settlement.evidence != ExecutionEvidence::NOT_EXECUTED_PROVEN ||
                (native_profit.units == 0 && !valuation)) &&
               (!settlement.net_profit ||
                (settlement.net_profit->units == native_profit.units &&
                 settlement.net_profit->precision == native_profit.precision &&
                 settlement.net_profit->currency == native_profit.currency)) &&
               (!valuation || valuation->valid());
    }
};

/// \brief Immutable second-stage fact that resolves a native settlement.
struct ValuationResolutionRecord {
    SettlementId settlement_id = 0;
    ValuationFact valuation;
    MoneyAmount logical_profit;
    CurrencyType logical_currency = CurrencyType::UNKNOWN;
    std::uint64_t state_revision = 0;
    std::string idempotency_key;
    std::uint32_t schema_version = trading_storage_schema_version;

    bool valid() const noexcept {
        return settlement_id != 0 && valuation.valid() && logical_profit.valid_metadata() &&
               logical_profit.currency == logical_currency && !idempotency_key.empty();
    }
};

/// \brief Complete durable checkpoint, including idempotency history.
struct SeriesCheckpoint {
    TradeSeries series;
    SeriesStatus status = SeriesStatus::ACTIVE;
    IntentId current_intent_id = 0;
    ExecutionGroupId current_group_id = 0;
    std::uint32_t current_step = 0;
    GroupOutcome current_outcome;
    std::vector<TradeSettlement> receipts;
    std::vector<IntentId> used_intents;
    std::vector<std::string> used_intent_keys;
    std::uint32_t schema_version = trading_storage_schema_version;
};

struct MoneyManagementStateRecord {
    std::string module_instance_id;
    std::string state_type;
    std::uint32_t schema_version = trading_storage_schema_version;
    std::uint64_t state_revision = 0;
    SettlementId last_settlement_id = 0;
    nlohmann::json payload = nlohmann::json::object();

    bool valid() const noexcept {
        return !module_instance_id.empty() && !state_type.empty();
    }
};

struct SettlementTransition {
    JournalEvent journal;
    SettlementRecord settlement;
    std::optional<SeriesCheckpoint> series;
    std::optional<PhysicalTradeRecord> physical_trade;
    std::optional<ReservationRecord> reservation;
    std::optional<MoneyManagementStateRecord> money_management;
    std::uint64_t expected_series_revision = 0;
    std::uint64_t expected_physical_trade_revision = 0;
    std::uint64_t expected_reservation_revision = 0;
    std::uint64_t expected_money_management_revision = 0;
    CurrencyType logical_currency = CurrencyType::UNKNOWN;
    std::vector<ReservationRecord> group_reservations;
    std::vector<std::uint64_t> expected_group_reservation_revisions;

    /// \brief Exact physical-member to reservation binding for group completion.
    ///
    /// The legacy group_reservations fields remain accepted for source
    /// compatibility, but new callers should use this explicit mapping.
    struct ReservationBinding {
        std::uint64_t trade_id = 0;
        ReservationRecord reservation;
        std::uint64_t expected_revision = 0;
    };
    std::vector<ReservationBinding> group_reservation_bindings;
    std::optional<JournalEvent> completion_journal;
};

struct ValuationTransition {
    JournalEvent journal;
    SettlementId settlement_id = 0;
    ValuationFact valuation;
    CurrencyType logical_currency = CurrencyType::UNKNOWN;
    std::optional<SeriesCheckpoint> series;
    std::optional<PhysicalTradeRecord> physical_trade;
    std::optional<ReservationRecord> reservation;
    std::optional<MoneyManagementStateRecord> money_management;
    std::uint64_t expected_series_revision = 0;
    std::uint64_t expected_physical_trade_revision = 0;
    std::uint64_t expected_reservation_revision = 0;
    std::uint64_t expected_money_management_revision = 0;
    std::vector<ReservationRecord> group_reservations;
    std::vector<std::uint64_t> expected_group_reservation_revisions;
    std::vector<SettlementTransition::ReservationBinding> group_reservation_bindings;
};

namespace detail {

inline std::pair<std::string, std::string> group_index_bounds(ExecutionGroupId group_id) {
    const auto prefix = std::to_string(group_id) + ":";
    return {prefix, std::to_string(group_id) + ";"};
}

inline constexpr const char* admission_scope_index_marker = "@schema";
inline constexpr std::uint32_t admission_scope_identity_version = 1;

inline nlohmann::json admission_scope_index_schema() {
    return {{"schema_version", trading_storage_schema_version},
            {"scope_identity_version", admission_scope_identity_version}};
}

inline std::string risk_scope_identity_key(std::uint64_t id) {
    return "@scope-kind:" + std::to_string(id);
}

inline std::pair<std::string, std::string> admission_scope_index_bounds(
    std::uint64_t risk_scope_id) {
    const auto prefix = "scope:" + std::to_string(risk_scope_id) + ":";
    return {prefix, "scope:" + std::to_string(risk_scope_id) + ";"};
}

inline std::string admission_scope_index_key(
    std::uint64_t risk_scope_id, const char* category, const std::string& identity) {
    return "scope:" + std::to_string(risk_scope_id) + ":" + category + ":" + identity;
}

inline nlohmann::json money_to_json(const MoneyAmount& value) {
    return {{"units", value.units}, {"precision", value.precision}, {"currency", value.currency}};
}

inline bool same_money(const MoneyAmount& lhs, const MoneyAmount& rhs) noexcept {
    return lhs.units == rhs.units && lhs.precision == rhs.precision &&
           lhs.currency == rhs.currency;
}

inline bool same_reservation_identity(
    const ReservationRecord& lhs, const ReservationRecord& rhs) noexcept {
    return lhs.reservation_id == rhs.reservation_id &&
           lhs.risk_scope_id == rhs.risk_scope_id &&
           lhs.risk_scope_kind == rhs.risk_scope_kind &&
           lhs.intent_id == rhs.intent_id &&
           lhs.execution_group.group_id == rhs.execution_group.group_id &&
           lhs.execution_group.expected_members == rhs.execution_group.expected_members &&
           lhs.cardinality == rhs.cardinality && same_money(lhs.stake, rhs.stake) &&
           same_money(lhs.potential_risk, rhs.potential_risk) &&
           lhs.idempotency_key == rhs.idempotency_key &&
           lhs.account_revision == rhs.account_revision;
}

inline bool canonical_settlement_before(
    const SettlementRecord& lhs, const SettlementRecord& rhs) noexcept {
    return optionx::trading_system::canonical_settlement_before(
        lhs.settlement, rhs.settlement);
}

inline bool reservation_matches_binding(
    const ReservationRecord& reservation,
    const RosterReservationBinding& binding,
    const ExecutionRosterRecord& roster) noexcept {
    const bool cardinality_matches = roster.expected_members == 1
        ? reservation.cardinality == ExecutionCardinality::EXACTLY_ONE
        : reservation.cardinality == ExecutionCardinality::MULTIPLE ||
          reservation.cardinality == ExecutionCardinality::SPLIT_GROUP;
    return reservation.reservation_id == binding.reservation_id &&
           reservation.risk_scope_id == binding.risk_scope_id &&
           reservation.intent_id == roster.intent_id &&
           reservation.execution_group.group_id == roster.group_id &&
           reservation.execution_group.expected_members == roster.expected_members &&
           cardinality_matches &&
           same_money(reservation.stake, binding.stake) &&
           same_money(reservation.potential_risk, binding.potential_risk) &&
           reservation.idempotency_key == binding.idempotency_key;
}

inline MoneyAmount money_from_json(const nlohmann::json& value) {
    return {
        value.value("units", std::int64_t{0}),
        value.value("precision", std::uint8_t{0}),
        value.value("currency", CurrencyType::UNKNOWN)
    };
}

inline nlohmann::json valuation_to_json(const ValuationFact& value) {
    return {
        {"source", value.source}, {"target", value.target},
        {"rate_numerator", value.rate_numerator},
        {"rate_denominator", value.rate_denominator},
        {"observed_at_ms", value.observed_at_ms}, {"provider", value.provider},
        {"snapshot_id", value.snapshot_id}, {"rounding_rule", value.rounding_rule},
        {"fresh", value.fresh}, {"precision", value.precision}
    };
}

inline ValuationFact valuation_from_json(const nlohmann::json& value) {
    return {
        value.value("source", CurrencyType::UNKNOWN),
        value.value("target", CurrencyType::UNKNOWN),
        value.value("rate_numerator", std::int64_t{0}),
        value.value("rate_denominator", std::int64_t{1}),
        value.value("observed_at_ms", std::int64_t{0}),
        value.value("provider", std::string{}),
        value.value("snapshot_id", std::string{}),
        value.value("rounding_rule", std::string{"EXACT_FIXED_POINT"}),
        value.value("fresh", true),
        value.value("precision", std::uint8_t{0})
    };
}

inline nlohmann::json settlement_to_json(const TradeSettlement& value) {
    nlohmann::json result = {
        {"settlement_id", value.settlement_id}, {"intent_id", value.intent_id},
        {"execution_group_id", value.execution_group_id}, {"trade_id", value.trade_id},
        {"kind", static_cast<int>(value.kind)}, {"evidence", static_cast<int>(value.evidence)}
    };
    if (value.evidence == ExecutionEvidence::NOT_EXECUTED_PROVEN) {
        result["evidence_version"] = 2;
    }
    if (value.net_profit) result["net_profit"] = money_to_json(*value.net_profit);
    return result;
}

inline TradeSettlement settlement_from_json(const nlohmann::json& value) {
    const auto version = value.value("evidence_version", nlohmann::json(1));
    const auto evidence = value.value("evidence", nlohmann::json(1));
    const auto kind = value.value("kind", nlohmann::json(5));
    if (!version.is_number_integer() || (version != 1 && version != 2)) {
        throw std::invalid_argument("unsupported settlement evidence version");
    }
    if (!evidence.is_number_integer() || evidence < 0 || evidence > 3 ||
        (version == 1 && evidence == 3) || (version == 2 && evidence != 3)) {
        throw std::invalid_argument("unsupported settlement evidence encoding");
    }
    if (!kind.is_number_integer() || kind < 0 || kind > 5) {
        throw std::invalid_argument("unsupported settlement outcome encoding");
    }
    TradeSettlement result;
    result.settlement_id = value.value("settlement_id", SettlementId{0});
    result.intent_id = value.value("intent_id", IntentId{0});
    result.execution_group_id = value.value("execution_group_id", ExecutionGroupId{0});
    result.trade_id = value.value("trade_id", std::uint64_t{0});
    result.kind = static_cast<OutcomeKind>(kind.get<int>());
    result.evidence = static_cast<ExecutionEvidence>(evidence.get<int>());
    if (value.contains("net_profit")) result.net_profit = money_from_json(value.at("net_profit"));
    return result;
}

inline nlohmann::json group_outcome_to_json(const GroupOutcome& value) {
    nlohmann::json result = {
        {"final", value.final}, {"unresolved", value.unresolved},
        {"all_members_terminal", value.all_members_terminal},
        {"completed_members", value.completed_members},
        {"aggregation_status", static_cast<int>(value.aggregation_status)}};
    if (value.kind) result["kind"] = static_cast<int>(*value.kind);
    if (value.net_profit) result["net_profit"] = money_to_json(*value.net_profit);
    return result;
}

inline GroupOutcome group_outcome_from_json(const nlohmann::json& value) {
    GroupOutcome result;
    result.final = value.value("final", false);
    result.unresolved = value.value("unresolved", false);
    result.all_members_terminal = value.value("all_members_terminal", false);
    result.completed_members = value.value("completed_members", std::uint32_t{0});
    result.aggregation_status = static_cast<AggregationStatus>(
        value.value("aggregation_status", 0));
    if (value.contains("kind")) {
        result.kind = static_cast<OutcomeKind>(value.at("kind").get<int>());
    }
    if (value.contains("net_profit")) result.net_profit = money_from_json(value.at("net_profit"));
    return result;
}

inline nlohmann::json journal_to_json(const JournalEvent& value) {
    return {
        {"event_id", value.event_id}, {"event_type", value.event_type},
        {"aggregate_id", value.aggregate_id}, {"state_revision", value.state_revision},
        {"schema_version", value.schema_version}, {"idempotency_key", value.idempotency_key},
        {"occurred_at_ms", value.occurred_at_ms}, {"payload", value.payload}
    };
}

inline JournalEvent journal_from_json(const nlohmann::json& value) {
    JournalEvent result;
    result.event_id = value.value("event_id", std::uint64_t{0});
    result.event_type = value.value("event_type", std::string{});
    result.aggregate_id = value.value("aggregate_id", std::string{});
    result.state_revision = value.value("state_revision", std::uint64_t{0});
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    result.idempotency_key = value.value("idempotency_key", std::string{});
    result.occurred_at_ms = value.value("occurred_at_ms", std::int64_t{0});
    result.payload = value.value("payload", nlohmann::json::object());
    return result;
}

inline nlohmann::json reservation_to_json(const ReservationRecord& value) {
    return {
        {"reservation_id", value.reservation_id}, {"risk_scope_id", value.risk_scope_id},
        {"risk_scope_kind", static_cast<int>(value.risk_scope_kind)},
        {"intent_id", value.intent_id}, {"execution_group", value.execution_group},
        {"cardinality", static_cast<int>(value.cardinality)}, {"stake", money_to_json(value.stake)},
        {"state", static_cast<int>(value.state)}, {"state_revision", value.state_revision},
        {"account_revision", value.account_revision},
        {"potential_risk", money_to_json(value.potential_risk)},
        {"idempotency_key", value.idempotency_key}, {"schema_version", value.schema_version}
    };
}

inline nlohmann::json physical_trade_to_json(const PhysicalTradeRecord& value) {
    return {{"trade_id", value.trade_id}, {"intent_id", value.intent_id},
            {"group_id", value.group_id}, {"account_id", value.account_id},
            {"risk_scope_id", value.risk_scope_id}, {"lifecycle_state", value.lifecycle_state},
            {"broker_trade_id", value.broker_trade_id}, {"state_revision", value.state_revision},
            {"schema_version", value.schema_version}};
}

inline PhysicalTradeRecord physical_trade_from_json(const nlohmann::json& value) {
    return {value.value("trade_id", std::uint64_t{0}), value.value("intent_id", IntentId{0}),
            value.value("group_id", ExecutionGroupId{0}), value.value("account_id", std::uint64_t{0}),
            value.value("risk_scope_id", std::uint64_t{0}),
            value.value("lifecycle_state", std::string{}),
            value.value("broker_trade_id", std::string{}),
            value.value("state_revision", std::uint64_t{0}),
            value.value("schema_version", std::uint32_t{0})};
}

inline nlohmann::json account_to_json(const AccountIdentityRecord& value) {
    return {{"account_id", value.account_id}, {"platform_type", value.platform_type},
            {"external_identity", value.external_identity}, {"realm", value.realm},
            {"canonical_account_id", value.canonical_account_id},
            {"risk_scope_id", value.risk_scope_id},
            {"identity_revision", value.identity_revision}, {"active", value.active},
            {"schema_version", value.schema_version}};
}

inline AccountIdentityRecord account_from_json(const nlohmann::json& value) {
    return {value.value("account_id", std::uint64_t{0}),
            value.value("platform_type", std::string{}),
            value.value("external_identity", std::string{}),
            value.value("realm", std::string{}),
            value.value("canonical_account_id", std::uint64_t{0}),
            value.value("risk_scope_id", std::uint64_t{0}),
            value.value("identity_revision", std::uint64_t{0}),
            value.value("active", true),
            value.value("schema_version", std::uint32_t{0})};
}

inline nlohmann::json risk_scope_gate_to_json(const RiskScopeGateRecord& value) {
    return {{"risk_scope_id", value.risk_scope_id}, {"related_scope_id", value.related_scope_id},
            {"state", static_cast<int>(value.state)}, {"conflict_id", value.conflict_id},
            {"state_revision", value.state_revision}, {"schema_version", value.schema_version}};
}

inline RiskScopeGateRecord risk_scope_gate_from_json(const nlohmann::json& value) {
    return {value.value("risk_scope_id", std::uint64_t{0}),
            value.value("related_scope_id", std::uint64_t{0}),
            static_cast<RiskScopeGateState>(value.value("state", 1)),
            value.value("conflict_id", std::string{}),
            value.value("state_revision", std::uint64_t{0}),
            value.value("schema_version", std::uint32_t{0})};
}

inline ReservationRecord reservation_from_json(const nlohmann::json& value) {
    ReservationRecord result;
    result.reservation_id = value.value("reservation_id", std::uint64_t{0});
    result.risk_scope_id = value.value("risk_scope_id", std::uint64_t{0});
    result.risk_scope_kind = static_cast<RiskScopeKind>(value.value("risk_scope_kind", 0));
    result.intent_id = value.value("intent_id", IntentId{0});
    result.execution_group = value.value("execution_group", ExecutionGroupIdentity{});
    result.cardinality = static_cast<ExecutionCardinality>(value.value("cardinality", 0));
    result.stake = money_from_json(value.value("stake", nlohmann::json::object()));
    result.state = static_cast<RiskReservationState>(value.value("state", 0));
    result.state_revision = value.value("state_revision", std::uint64_t{0});
    result.account_revision = value.value("account_revision", std::uint64_t{0});
    result.potential_risk = money_from_json(value.value("potential_risk", nlohmann::json::object()));
    result.idempotency_key = value.value("idempotency_key", std::string{});
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    return result;
}

inline nlohmann::json roster_to_json(const ExecutionRosterRecord& value) {
    nlohmann::json members = nlohmann::json::array();
    for (const auto& member : value.members) {
        members.push_back({{"trade_id", member.trade_id}, {"account_id", member.account_id},
                           {"risk_scope_id", member.risk_scope_id}, {"stake", money_to_json(member.stake)}});
    }
    nlohmann::json reservation_bindings = nlohmann::json::array();
    for (const auto& binding : value.reservation_bindings) {
        reservation_bindings.push_back({
            {"trade_id", binding.trade_id}, {"reservation_id", binding.reservation_id},
            {"risk_scope_id", binding.risk_scope_id}, {"stake", money_to_json(binding.stake)},
            {"potential_risk", money_to_json(binding.potential_risk)},
            {"idempotency_key", binding.idempotency_key}});
    }
    return {{"group_id", value.group_id}, {"intent_id", value.intent_id},
            {"expected_members", value.expected_members}, {"members", std::move(members)},
            {"reservation_bindings", std::move(reservation_bindings)},
            {"schema_version", value.schema_version}};
}

inline ExecutionRosterRecord roster_from_json(const nlohmann::json& value) {
    ExecutionRosterRecord result;
    result.group_id = value.value("group_id", ExecutionGroupId{0});
    result.intent_id = value.value("intent_id", IntentId{0});
    result.expected_members = value.value("expected_members", std::uint32_t{0});
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    for (const auto& item : value.value("members", nlohmann::json::array())) {
        result.members.push_back({item.value("trade_id", std::uint64_t{0}),
                                  item.value("account_id", std::uint64_t{0}),
                                  item.value("risk_scope_id", std::uint64_t{0}),
                                  money_from_json(item.value("stake", nlohmann::json::object()))});
    }
    for (const auto& item : value.value("reservation_bindings", nlohmann::json::array())) {
        result.reservation_bindings.push_back({
            item.value("trade_id", std::uint64_t{0}),
            item.value("reservation_id", std::uint64_t{0}),
            item.value("risk_scope_id", std::uint64_t{0}),
            money_from_json(item.value("stake", nlohmann::json::object())),
            money_from_json(item.value("potential_risk", nlohmann::json::object())),
            item.value("idempotency_key", std::string{})});
    }
    return result;
}

inline nlohmann::json settlement_record_to_json(const SettlementRecord& value) {
    nlohmann::json result = {{"settlement", settlement_to_json(value.settlement)},
                             {"native_profit", money_to_json(value.native_profit)},
                             {"logical_outcome_ready", value.logical_outcome_ready},
                             {"schema_version", value.schema_version}};
    if (value.valuation) result["valuation"] = valuation_to_json(*value.valuation);
    return result;
}

inline SettlementRecord settlement_record_from_json(const nlohmann::json& value) {
    SettlementRecord result;
    result.settlement = settlement_from_json(value.value("settlement", nlohmann::json::object()));
    result.native_profit = money_from_json(value.value("native_profit", nlohmann::json::object()));
    result.logical_outcome_ready = value.value("logical_outcome_ready", false);
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    if (value.contains("valuation")) result.valuation = valuation_from_json(value.at("valuation"));
    return result;
}

inline nlohmann::json valuation_resolution_to_json(const ValuationResolutionRecord& value) {
    return {{"settlement_id", value.settlement_id}, {"valuation", valuation_to_json(value.valuation)},
            {"logical_profit", money_to_json(value.logical_profit)},
            {"logical_currency", value.logical_currency}, {"state_revision", value.state_revision},
            {"idempotency_key", value.idempotency_key}, {"schema_version", value.schema_version}};
}

inline ValuationResolutionRecord valuation_resolution_from_json(const nlohmann::json& value) {
    return {value.value("settlement_id", SettlementId{0}),
            valuation_from_json(value.value("valuation", nlohmann::json::object())),
            money_from_json(value.value("logical_profit", nlohmann::json::object())),
            value.value("logical_currency", CurrencyType::UNKNOWN),
            value.value("state_revision", std::uint64_t{0}),
            value.value("idempotency_key", std::string{}),
            value.value("schema_version", std::uint32_t{0})};
}

inline nlohmann::json checkpoint_to_json(const SeriesCheckpoint& value) {
    nlohmann::json receipts = nlohmann::json::array();
    for (const auto& receipt : value.receipts) receipts.push_back(settlement_to_json(receipt));
    return {{"series", value.series}, {"status", static_cast<int>(value.status)},
            {"current_intent_id", value.current_intent_id}, {"current_group_id", value.current_group_id},
            {"current_step", value.current_step}, {"current_outcome", group_outcome_to_json(value.current_outcome)},
            {"receipts", std::move(receipts)},
            {"used_intents", value.used_intents}, {"used_intent_keys", value.used_intent_keys},
            {"schema_version", value.schema_version}};
}

inline SeriesCheckpoint checkpoint_from_json(const nlohmann::json& value) {
    SeriesCheckpoint result;
    result.series = value.value("series", TradeSeries{});
    result.status = static_cast<SeriesStatus>(value.value("status", 0));
    result.current_intent_id = value.value("current_intent_id", IntentId{0});
    result.current_group_id = value.value("current_group_id", ExecutionGroupId{0});
    result.current_step = value.value("current_step", std::uint32_t{0});
    result.current_outcome = group_outcome_from_json(
        value.value("current_outcome", nlohmann::json::object()));
    for (const auto& receipt : value.value("receipts", nlohmann::json::array())) {
        result.receipts.push_back(settlement_from_json(receipt));
    }
    result.used_intents = value.value("used_intents", std::vector<IntentId>{});
    result.used_intent_keys = value.value("used_intent_keys", std::vector<std::string>{});
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    return result;
}

inline nlohmann::json mm_to_json(const MoneyManagementStateRecord& value) {
    return {{"module_instance_id", value.module_instance_id}, {"state_type", value.state_type},
            {"schema_version", value.schema_version}, {"state_revision", value.state_revision},
            {"last_settlement_id", value.last_settlement_id}, {"payload", value.payload}};
}

inline MoneyManagementStateRecord mm_from_json(const nlohmann::json& value) {
    MoneyManagementStateRecord result;
    result.module_instance_id = value.value("module_instance_id", std::string{});
    result.state_type = value.value("state_type", std::string{});
    result.schema_version = value.value("schema_version", std::uint32_t{0});
    result.state_revision = value.value("state_revision", std::uint64_t{0});
    result.last_settlement_id = value.value("last_settlement_id", SettlementId{0});
    result.payload = value.value("payload", nlohmann::json::object());
    return result;
}

inline bool json_equal(const std::string& lhs, const nlohmann::json& rhs) {
    try { return nlohmann::json::parse(lhs) == rhs; } catch (...) { return false; }
}

inline bool valid_group_outcome(const GroupOutcome& value) noexcept {
    const bool valid_aggregation_status =
        value.aggregation_status == AggregationStatus::PENDING ||
        value.aggregation_status == AggregationStatus::READY ||
        value.aggregation_status == AggregationStatus::NUMERIC_OVERFLOW;
    if (!valid_aggregation_status || value.completed_members == 0 && value.all_members_terminal) {
        return false;
    }
    if (value.kind) {
        const auto kind = *value.kind;
        if (kind != OutcomeKind::WIN && kind != OutcomeKind::LOSS &&
            kind != OutcomeKind::DRAW && kind != OutcomeKind::REJECTED &&
            kind != OutcomeKind::CANCELLED && kind != OutcomeKind::UNKNOWN) {
            return false;
        }
    }
    return !value.net_profit || value.net_profit->valid_metadata();
}

inline bool durable_record_valid(const JournalEvent& value) noexcept {
    return value.event_id != 0 && !value.event_type.empty() &&
           !value.aggregate_id.empty() && !value.idempotency_key.empty();
}

inline bool durable_record_valid(const TradeIntent& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const SettlementRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const ValuationResolutionRecord& value) noexcept {
    return value.valid();
}
inline bool durable_record_valid(const ExecutionRosterRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const ReservationRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const PhysicalTradeRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const AccountIdentityRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const RiskScopeGateRecord& value) noexcept { return value.valid(); }
inline bool durable_record_valid(const MoneyManagementStateRecord& value) noexcept {
    return value.valid();
}

inline bool durable_record_valid(const SeriesCheckpoint& value) noexcept {
    const bool valid_status = value.status == SeriesStatus::ACTIVE ||
                              value.status == SeriesStatus::WAITING_OUTCOME ||
                              value.status == SeriesStatus::UNRESOLVED ||
                              value.status == SeriesStatus::COMPLETED ||
                              value.status == SeriesStatus::BLOCKED_ERROR;
    if (!value.series.valid() || !valid_status || !valid_group_outcome(value.current_outcome)) {
        return false;
    }
    const bool idle_status = value.status == SeriesStatus::ACTIVE ||
                             value.status == SeriesStatus::COMPLETED;
    const bool pending_status = value.status == SeriesStatus::WAITING_OUTCOME ||
                                value.status == SeriesStatus::UNRESOLVED ||
                                value.status == SeriesStatus::BLOCKED_ERROR;
    if ((idle_status && (value.current_intent_id != 0 || value.current_group_id != 0)) ||
        (pending_status && (value.current_intent_id == 0 || value.current_group_id == 0))) {
        return false;
    }
    std::set<SettlementId> settlement_ids;
    for (const auto& receipt : value.receipts) {
        if (!receipt.valid() || !settlement_ids.insert(receipt.settlement_id).second) return false;
    }
    for (const auto intent_id : value.used_intents) {
        if (intent_id == 0) return false;
    }
    if (std::set<IntentId>(value.used_intents.begin(), value.used_intents.end()).size() !=
        value.used_intents.size()) return false;
    for (const auto& key : value.used_intent_keys) {
        if (key.empty()) return false;
    }
    if (std::set<std::string>(value.used_intent_keys.begin(), value.used_intent_keys.end()).size() !=
        value.used_intent_keys.size()) return false;
    return true;
}

template<class T>
bool durable_record_valid(const T&) noexcept { return true; }

inline std::optional<MoneyAmount> convert_money(
    const MoneyAmount& native, const ValuationFact& valuation, CurrencyType target) {
    if (!native.valid_metadata() || !valuation.valid() || !valuation.fresh ||
        valuation.source != native.currency || valuation.target != target ||
        valuation.precision > detail::max_money_precision ||
        (valuation.rounding_rule != "EXACT_FIXED_POINT" &&
         valuation.rounding_rule != "ROUND_HALF_UP")) {
        return std::nullopt;
    }

    std::uint64_t numerator = static_cast<std::uint64_t>(valuation.rate_numerator);
    std::uint64_t denominator = static_cast<std::uint64_t>(valuation.rate_denominator);
    const auto scale = valuation.precision > native.precision
        ? detail::power_of_ten(static_cast<std::uint8_t>(valuation.precision - native.precision))
        : detail::power_of_ten(static_cast<std::uint8_t>(native.precision - valuation.precision));
    if (valuation.precision > native.precision) {
        const auto divisor = std::gcd(numerator, denominator);
        numerator /= divisor;
        denominator /= divisor;
        if (scale != 0 && numerator > (std::numeric_limits<std::uint64_t>::max)() / scale) {
            return std::nullopt;
        }
        numerator *= scale;
    } else if (valuation.precision < native.precision) {
        const auto divisor = std::gcd(numerator, denominator);
        numerator /= divisor;
        denominator /= divisor;
        if (scale != 0 && denominator > (std::numeric_limits<std::uint64_t>::max)() / scale) {
            return std::nullopt;
        }
        denominator *= scale;
    }

    const bool negative = native.units < 0;
    const std::uint64_t magnitude = negative
        ? static_cast<std::uint64_t>(-(native.units + 1)) + 1
        : static_cast<std::uint64_t>(native.units);
    const auto first_divisor = std::gcd(magnitude, denominator);
    const auto reduced_magnitude = magnitude / first_divisor;
    denominator /= first_divisor;
    const auto second_divisor = std::gcd(numerator, denominator);
    numerator /= second_divisor;
    denominator /= second_divisor;
    if (reduced_magnitude != 0 && numerator >
        (std::numeric_limits<std::uint64_t>::max)() / reduced_magnitude) {
        return std::nullopt;
    }
    const auto product = reduced_magnitude * numerator;
    auto result_magnitude = product / denominator;
    const auto remainder = product % denominator;
    if (remainder != 0) {
        if (valuation.rounding_rule == "EXACT_FIXED_POINT") return std::nullopt;
        if (remainder >= denominator - remainder) {
            if (result_magnitude == (std::numeric_limits<std::uint64_t>::max)()) return std::nullopt;
            ++result_magnitude;
        }
    }
    const auto max_positive = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
    const auto max_magnitude = negative ? max_positive + 1 : max_positive;
    if (result_magnitude > max_magnitude) return std::nullopt;
    MoneyAmount result{0, valuation.precision, target};
    if (!negative) {
        result.units = static_cast<std::int64_t>(result_magnitude);
    } else if (result_magnitude == max_positive + 1) {
        result.units = (std::numeric_limits<std::int64_t>::min)();
    } else {
        result.units = -static_cast<std::int64_t>(result_magnitude);
    }
    return result;
}

inline bool same_group_outcome(const GroupOutcome& lhs, const GroupOutcome& rhs) noexcept {
    if (lhs.final != rhs.final || lhs.unresolved != rhs.unresolved ||
        lhs.all_members_terminal != rhs.all_members_terminal ||
        lhs.completed_members != rhs.completed_members ||
        lhs.aggregation_status != rhs.aggregation_status || lhs.kind != rhs.kind ||
        lhs.net_profit.has_value() != rhs.net_profit.has_value()) {
        return false;
    }
    if (!lhs.net_profit) return true;
    return lhs.net_profit->units == rhs.net_profit->units &&
           lhs.net_profit->precision == rhs.net_profit->precision &&
           lhs.net_profit->currency == rhs.net_profit->currency;
}

} // namespace detail

/// \class TradingSystemStorage
/// \brief Owns one shared MDBX environment and the Batch 5B named tables.
class TradingSystemStorage {
public:
    explicit TradingSystemStorage(mdbxc::Config config)
        : m_config(normalize_config(std::move(config))), m_connection(mdbxc::Connection::create(m_config)),
          m_journal(m_connection, "ts_journal"), m_journal_ids(m_connection, "ts_journal_ids"),
          m_intents(m_connection, "ts_intents"), m_rosters(m_connection, "ts_rosters"),
          m_reservations(m_connection, "ts_reservations"),
          m_physical_trades(m_connection, "ts_physical_trades"),
          m_accounts(m_connection, "ts_accounts"),
          m_risk_scope_gates(m_connection, "ts_risk_scope_gates"),
          m_admission_scope_index(m_connection, "ts_admission_scope_index"),
          m_settlements(m_connection, "ts_settlements"),
          m_group_settlement_index(m_connection, "ts_group_settlement_index"),
          m_valuation_resolutions(m_connection, "ts_valuation_resolutions"),
          m_series(m_connection, "ts_series"), m_mm_state(m_connection, "ts_mm_state"),
          m_sequences(m_connection, "ts_sequences"),
          m_outbox(m_connection, "ts_outbox"), m_outbox_pending(m_connection, "ts_outbox_pending"),
          m_outbox_acks(m_connection, "ts_outbox_acks"), m_outbox_meta(m_connection, "ts_outbox_meta"),
          m_recovery_index(m_connection, "ts_recovery_index") {
        audit_admission_scope_index();
        audit_recovery_index();
    }

    ~TradingSystemStorage() {
        if (m_connection && m_connection->is_connected()) m_connection->shutdown();
    }

    const std::shared_ptr<mdbxc::Connection>& connection() const noexcept { return m_connection; }

    TradingSystemStorage(const TradingSystemStorage&) = delete;
    TradingSystemStorage& operator=(const TradingSystemStorage&) = delete;

    StorageReadResult<JournalEvent> journal_by_key(const std::string& key) const {
        return read_json<JournalEvent>(m_journal, key, detail::journal_from_json);
    }

    /// \brief Reads journal facts used by the future recovery stage.
    ///
    /// An empty event type returns all events. The query is read-only and
    /// returns canonical facts, not mutable runtime projections.
    StorageCollectionResult<JournalEvent> journal_events(
        const std::string& event_type = {}) const {
        return read_all_json<JournalEvent>(
            m_journal, detail::journal_from_json,
            [&event_type](const JournalEvent& value) {
                return event_type.empty() || value.event_type == event_type;
            });
    }

    StorageReadResult<TradeIntent> intent(IntentId id) const {
        return read_json<TradeIntent>(m_intents, std::to_string(id),
                                      [](const nlohmann::json& value) {
                                          return value.contains("intent")
                                              ? value.at("intent").get<TradeIntent>()
                                              : value.get<TradeIntent>();
                                      });
    }

    StorageReadResult<SettlementRecord> settlement(SettlementId id) const {
        return read_json<SettlementRecord>(m_settlements, std::to_string(id), detail::settlement_record_from_json);
    }

    StorageReadResult<SettlementRecord> settlement(
        SettlementId id, const mdbxc::Transaction& transaction) const {
        return read_json_in_transaction<SettlementRecord>(
            m_settlements, std::to_string(id), detail::settlement_record_from_json, transaction);
    }

    StorageReadResult<ValuationResolutionRecord> valuation_resolution(SettlementId id) const {
        return read_json<ValuationResolutionRecord>(
            m_valuation_resolutions, std::to_string(id), detail::valuation_resolution_from_json);
    }

    StorageCollectionResult<SettlementRecord> settlements_for_group(
        ExecutionGroupId id) const {
        try {
            std::vector<SettlementRecord> values;
            const auto bounds = detail::group_index_bounds(id);
            const auto index_entries = m_group_settlement_index.range<std::vector>(
                bounds.first, bounds.second);
            for (const auto& entry : index_entries) {
                if (entry.first.rfind(bounds.first, 0) != 0) {
                    return {StorageResultKind::STORAGE_ERROR, {},
                            "group settlement index range contains an invalid key"};
                }
                const auto indexed_id = std::stoull(entry.second);
                const auto key_id = std::stoull(entry.first.substr(bounds.first.size()));
                if (indexed_id == 0 || indexed_id != key_id) {
                    return {StorageResultKind::STORAGE_ERROR, {},
                            "group settlement index key/value mismatch"};
                }
                const auto value = settlement(indexed_id);
                if (value.kind == StorageResultKind::NOT_FOUND) {
                    return {StorageResultKind::STORAGE_ERROR, {},
                            "group settlement index points to missing fact"};
                }
                if (value.kind != StorageResultKind::APPLIED || !value.value) {
                    return {value.kind, {}, value.message};
                }
                if (value.value->settlement.execution_group_id != id) {
                    return {StorageResultKind::STORAGE_ERROR, {},
                            "group settlement index points to another group"};
                }
                values.push_back(*value.value);
            }
            return {StorageResultKind::APPLIED, std::move(values), {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, {}, error.what()};
        }
    }

    StorageCollectionResult<SettlementRecord> settlements_for_group(
        ExecutionGroupId id, const mdbxc::Transaction& transaction) const {
        try {
            std::vector<SettlementRecord> values;
            const auto bounds = detail::group_index_bounds(id);
            const auto index_entries = m_group_settlement_index.range<std::vector>(
                bounds.first, bounds.second, transaction);
            for (const auto& entry : index_entries) {
                if (entry.first.rfind(bounds.first, 0) != 0)
                    return {StorageResultKind::STORAGE_ERROR, {}, "invalid group settlement index key"};
                const auto settlement_id = std::stoull(entry.second);
                const auto key_id = std::stoull(entry.first.substr(bounds.first.size()));
                if (settlement_id == 0 || settlement_id != key_id)
                    return {StorageResultKind::STORAGE_ERROR, {}, "group settlement index key/value mismatch"};
                const auto value = settlement(settlement_id, transaction);
                if (value.kind == StorageResultKind::NOT_FOUND)
                    return {StorageResultKind::STORAGE_ERROR, {}, "group index points to missing fact"};
                if (!value.found()) return {value.kind, {}, value.message};
                if (value.value->settlement.execution_group_id != id)
                    return {StorageResultKind::STORAGE_ERROR, {}, "group index points to another group"};
                values.push_back(*value.value);
            }
            return {StorageResultKind::APPLIED, std::move(values), {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, {}, error.what()};
        }
    }

    StorageCollectionResult<SettlementRecord> pending_valuations() const {
        auto all = read_all_json<SettlementRecord>(
            m_settlements, detail::settlement_record_from_json,
            [](const SettlementRecord&) { return true; });
        if (!all.succeeded()) return all;

        StorageCollectionResult<SettlementRecord> result{StorageResultKind::APPLIED, {}, {}};
        for (const auto& value : all.values) {
            if (value.logical_outcome_ready) continue;
            const auto resolution = valuation_resolution(value.settlement.settlement_id);
            if (resolution.kind == StorageResultKind::NOT_FOUND) {
                result.values.push_back(value);
            } else if (resolution.kind != StorageResultKind::APPLIED) {
                return {resolution.kind, {}, resolution.message};
            }
        }
        return result;
    }

    StorageReadResult<ExecutionRosterRecord> roster(ExecutionGroupId id) const {
        return read_json<ExecutionRosterRecord>(m_rosters, std::to_string(id), detail::roster_from_json);
    }

    StorageReadResult<ExecutionRosterRecord> roster(
        ExecutionGroupId id, const mdbxc::Transaction& transaction) const {
        return read_json_in_transaction<ExecutionRosterRecord>(
            m_rosters, std::to_string(id), detail::roster_from_json, transaction);
    }

    StorageReadResult<ReservationRecord> reservation(std::uint64_t id) const {
        return read_json<ReservationRecord>(m_reservations, std::to_string(id), detail::reservation_from_json);
    }

    StorageCollectionResult<ReservationRecord> reservations_for_scope(
        std::uint64_t risk_scope_id) const {
        return read_all_json<ReservationRecord>(
            m_reservations, detail::reservation_from_json,
            [risk_scope_id](const ReservationRecord& value) {
                return value.risk_scope_id == risk_scope_id;
            });
    }

    StorageCollectionResult<ReservationRecord> reservations() const {
        return read_all_json<ReservationRecord>(
            m_reservations, detail::reservation_from_json,
            [](const ReservationRecord&) { return true; });
    }

    StorageReadResult<PhysicalTradeRecord> physical_trade(std::uint64_t id) const {
        return read_json<PhysicalTradeRecord>(m_physical_trades, std::to_string(id),
                                              detail::physical_trade_from_json);
    }

    StorageReadResult<PhysicalTradeRecord> physical_trade(
        std::uint64_t id, const mdbxc::Transaction& transaction) const {
        return read_json_in_transaction<PhysicalTradeRecord>(
            m_physical_trades, std::to_string(id), detail::physical_trade_from_json, transaction);
    }

    StorageReadResult<AccountIdentityRecord> account(std::uint64_t id) const {
        return read_json<AccountIdentityRecord>(m_accounts, std::to_string(id),
                                                detail::account_from_json);
    }

    StorageReadResult<RiskScopeGateRecord> risk_scope_gate(std::uint64_t id) const {
        return read_json<RiskScopeGateRecord>(m_risk_scope_gates, std::to_string(id),
                                              detail::risk_scope_gate_from_json);
    }

    StorageCollectionResult<RiskScopeGateRecord> risk_scope_gates() const {
        return read_all_json<RiskScopeGateRecord>(
            m_risk_scope_gates, detail::risk_scope_gate_from_json,
            [](const RiskScopeGateRecord&) { return true; });
    }

    StorageCollectionResult<AccountIdentityRecord> accounts_for_scope(
        std::uint64_t risk_scope_id) const {
        return read_all_json<AccountIdentityRecord>(
            m_accounts, detail::account_from_json,
            [risk_scope_id](const AccountIdentityRecord& value) {
                return value.risk_scope_id == risk_scope_id;
            });
    }

    StorageCollectionResult<PhysicalTradeRecord> physical_trades_in_state(
        const std::string& lifecycle_state) const {
        return read_all_json<PhysicalTradeRecord>(
            m_physical_trades, detail::physical_trade_from_json,
            [&lifecycle_state](const PhysicalTradeRecord& value) {
                return lifecycle_state.empty() || value.lifecycle_state == lifecycle_state;
            });
    }

    StorageReadResult<SeriesCheckpoint> series(SeriesId id) const {
        return read_json<SeriesCheckpoint>(m_series, std::to_string(id), detail::checkpoint_from_json);
    }

    StorageReadResult<SeriesCheckpoint> series(
        SeriesId id, const mdbxc::Transaction& transaction) const {
        return read_json_in_transaction<SeriesCheckpoint>(
            m_series, std::to_string(id), detail::checkpoint_from_json, transaction);
    }

    StorageReadResult<MoneyManagementStateRecord> money_management(const std::string& id) const {
        return read_json<MoneyManagementStateRecord>(m_mm_state, id, detail::mm_from_json);
    }

    StorageReadResult<MoneyManagementStateRecord> money_management(
        const std::string& id, const mdbxc::Transaction& transaction) const {
        return read_json_in_transaction<MoneyManagementStateRecord>(
            m_mm_state, id, detail::mm_from_json, transaction);
    }

    /// \brief Performs the full roster/reservation integrity audit.
    ///
    /// This is an explicit startup or maintenance operation. Ordinary writes
    /// validate only records touched by their Unit of Work.
    StorageResult audit_roster_reservation_bindings() const {
        try {
            auto transaction = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
            std::vector<std::pair<std::string, std::string>> encoded_rosters;
            m_rosters.load(encoded_rosters, transaction);
            for (const auto& entry : encoded_rosters) {
                const auto roster = detail::roster_from_json(
                    nlohmann::json::parse(entry.second));
                if (!roster.valid()) {
                    return {StorageResultKind::STORAGE_ERROR,
                            "invalid execution roster bindings"};
                }
                for (const auto& binding : roster.reservation_bindings) {
                    const auto encoded_reservation = m_reservations.find(
                        std::to_string(binding.reservation_id), transaction);
                    if (!encoded_reservation) {
                        return {StorageResultKind::INVALID_STATE,
                                "execution roster reservation is missing"};
                    }
                    const auto reservation = detail::reservation_from_json(
                        nlohmann::json::parse(*encoded_reservation));
                    if (!reservation.valid() ||
                        !detail::reservation_matches_binding(reservation, binding, roster)) {
                        return {StorageResultKind::CONFLICT,
                                "execution roster reservation binding conflicts"};
                    }
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, error.what()};
        }
    }

    class UnitOfWork;
    UnitOfWork begin();

    /// \brief Bounded per-consumer page; no transaction survives the return.
    StorageCollectionResult<DurableNotification> pending_notifications(
        const std::string& consumer, std::size_t max_items = notification_page_max_items,
        std::size_t max_bytes = notification_page_max_bytes) const;
    StorageReadResult<DurableNotification> notification(const std::string& id) const;

    /// \brief Full startup/maintenance comparison against canonical facts.
    StorageResult audit_admission_scope_index();

    /// \brief Explicit full comparison; this shadow index never authorizes execution.
    StorageResult audit_recovery_index();
    /// \brief Reads a bounded account/scope page from an audited shadow generation.
    RecoveryDiscoveryPage recovery_discovery(const RecoveryDiscoveryQuery& query) const;

    bool admission_scope_index_verified() const {
        std::lock_guard<std::mutex> lock(m_write_mutex);
        return m_admission_scope_index_verified;
    }

private:
    friend class UnitOfWork;
    friend class detail::RecoveryDiscoveryIndex;
    mdbxc::Config m_config;
    std::shared_ptr<mdbxc::Connection> m_connection;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_journal;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_journal_ids;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_intents;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_rosters;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_reservations;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_physical_trades;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_accounts;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_risk_scope_gates;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_admission_scope_index;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_settlements;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_group_settlement_index;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_valuation_resolutions;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_series;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_mm_state;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_sequences;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_outbox;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_outbox_pending;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_outbox_acks;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_outbox_meta;
    mutable mdbxc::KeyValueTable<std::string, std::string> m_recovery_index;
    std::uint64_t m_verified_recovery_generation = 0;
    mutable std::mutex m_write_mutex;
    bool m_admission_scope_index_verified = true;

    static mdbxc::Config normalize_config(mdbxc::Config config) {
        if (config.max_dbs < 32) config.max_dbs = 32;
        return config;
    }

    template<class T, class Parser>
    StorageReadResult<T> read_json_in_transaction(
        const mdbxc::KeyValueTable<std::string, std::string>& table,
        const std::string& key, Parser parser, const mdbxc::Transaction& transaction) const {
        try {
            const auto value = table.find(key, transaction);
            if (!value) return {StorageResultKind::NOT_FOUND, std::nullopt, {}};
            const auto document = nlohmann::json::parse(*value);
            if (!document.contains("schema_version")) {
                return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                        "missing durable schema"};
            }
            if (document.at("schema_version").get<std::uint32_t>() != trading_storage_schema_version) {
                return {StorageResultKind::UNSUPPORTED_SCHEMA, std::nullopt, "unsupported durable schema"};
            }
            auto parsed = parser(document);
            if (!detail::durable_record_valid(parsed)) {
                return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                        "invalid durable record"};
            }
            return {StorageResultKind::APPLIED, std::move(parsed), {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, std::nullopt, error.what()};
        }
    }

    template<class T, class Parser>
    StorageReadResult<T> read_json(const mdbxc::KeyValueTable<std::string, std::string>& table,
                                   const std::string& key, Parser parser) const {
        try {
            auto transaction = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
            return read_json_in_transaction<T>(table, key, parser, transaction);
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, std::nullopt, error.what()};
        }
    }

    template<class T, class Parser, class Predicate>
    StorageCollectionResult<T> read_all_json(
        mdbxc::KeyValueTable<std::string, std::string>& table,
        Parser parser,
        Predicate predicate) const {
        try {
            std::vector<std::pair<std::string, std::string>> encoded;
            table.load(encoded);
            std::vector<T> values;
            values.reserve(encoded.size());
            for (const auto& entry : encoded) {
                const auto document = nlohmann::json::parse(entry.second);
                if (!document.contains("schema_version")) {
                    return {StorageResultKind::STORAGE_ERROR, {}, "missing durable schema"};
                }
                if (document.at("schema_version").get<std::uint32_t>() !=
                    trading_storage_schema_version) {
                    return {StorageResultKind::UNSUPPORTED_SCHEMA, {},
                            "unsupported durable schema"};
                }
                auto parsed = parser(document);
                if (!detail::durable_record_valid(parsed)) {
                    return {StorageResultKind::STORAGE_ERROR, {}, "invalid durable record"};
                }
                if (predicate(parsed)) values.push_back(std::move(parsed));
            }
            return {StorageResultKind::APPLIED, std::move(values), {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, {}, error.what()};
        }
    }
};

/// \class TradingSystemStorage::UnitOfWork
/// \brief Coordinates all Batch 5B writes through one transaction.
class TradingSystemStorage::UnitOfWork {
public:
    explicit UnitOfWork(TradingSystemStorage& storage)
        : m_storage(storage), m_write_lock(storage.m_write_mutex),
          m_transaction(storage.m_connection->transaction(mdbxc::TransactionMode::WRITABLE)) {}

    ~UnitOfWork() {
        if (!m_closed) m_transaction.rollback();
    }

    UnitOfWork(const UnitOfWork&) = delete;
    UnitOfWork& operator=(const UnitOfWork&) = delete;

    StorageReadResult<JournalEvent> journal_by_key(const std::string& key) {
        ++m_journal_point_reads;
        return read_json<JournalEvent>(m_storage.m_journal, key, detail::journal_from_json);
    }

    StorageReadResult<TradeIntent> intent(IntentId id) {
        return read_json<TradeIntent>(m_storage.m_intents, std::to_string(id),
            [](const nlohmann::json& value) {
                return value.contains("intent") ? value.at("intent").get<TradeIntent>() : value.get<TradeIntent>();
            });
    }

    StorageReadResult<ExecutionRosterRecord> roster(ExecutionGroupId id) {
        return read_json<ExecutionRosterRecord>(m_storage.m_rosters, std::to_string(id), detail::roster_from_json);
    }

    StorageReadResult<PhysicalTradeRecord> physical_trade(std::uint64_t id) {
        return read_json<PhysicalTradeRecord>(m_storage.m_physical_trades, std::to_string(id), detail::physical_trade_from_json);
    }

    StorageReadResult<ReservationRecord> reservation(std::uint64_t id) {
        return read_json<ReservationRecord>(m_storage.m_reservations, std::to_string(id), detail::reservation_from_json);
    }

    StorageReadResult<AccountIdentityRecord> account(std::uint64_t id) {
        return read_json<AccountIdentityRecord>(m_storage.m_accounts, std::to_string(id), detail::account_from_json);
    }

    StorageReadResult<SettlementRecord> settlement(SettlementId id) {
        return read_json<SettlementRecord>(m_storage.m_settlements, std::to_string(id), detail::settlement_record_from_json);
    }

    std::size_t journal_point_reads() const noexcept { return m_journal_point_reads; }
    std::size_t terminal_index_visits() const noexcept { return m_terminal_index_visits; }

    /// \brief Marks a failed staged transition uncommittable, including its earlier writes.
    StorageResult reject(StorageResult result) { return fail(std::move(result)); }

    /// \brief Durable opt-in for new transitions only; no implicit legacy backfill.
    StorageResult register_history_consumer(const std::string& source_namespace, const std::string& consumer);
    /// \brief Caller supplies the receipt only after target commit; never broker execution.
    StorageResult acknowledge_notification(const ProjectionReceipt& receipt);

    /// \brief Rebuilds and stages a complete shadow generation; caller must commit.
    StorageResult rebuild_recovery_index(std::uint64_t expected_generation = 0);

    StorageResult append_journal(const JournalEvent& event) {
        if (event.event_type == "GROUP_COMPLETION") {
            return fail({StorageResultKind::INVALID_STATE,
                         "group completion requires the validated atomic transition"});
        }
        return append_journal_validated(event);
    }

private:
    template<class T, class Parser>
    StorageReadResult<T> read_json(
        const mdbxc::KeyValueTable<std::string, std::string>& table,
        const std::string& key, Parser parser) {
        try {
            const auto encoded = table.find(key, m_transaction);
            if (!encoded) return {StorageResultKind::NOT_FOUND, std::nullopt, {}};
            const auto value = nlohmann::json::parse(*encoded);
            if (value.at("schema_version") != trading_storage_schema_version) {
                return {StorageResultKind::UNSUPPORTED_SCHEMA, std::nullopt, "unsupported durable schema"};
            }
            auto parsed = parser(value);
            if (!detail::durable_record_valid(parsed)) {
                return {StorageResultKind::STORAGE_ERROR, std::nullopt, "invalid durable record"};
            }
            return {StorageResultKind::APPLIED, std::move(parsed), {}};
        } catch (const std::exception& error) {
            return {StorageResultKind::STORAGE_ERROR, std::nullopt, error.what()};
        }
    }

    StorageResult append_journal_validated(const JournalEvent& event) {
        if (!valid_schema(event.schema_version) || event.event_id == 0 ||
            event.event_type.empty() || event.aggregate_id.empty() || event.idempotency_key.empty()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid journal identity or schema"});
        }
        try {
            if (event.event_type == "EXECUTION_OPERATION" ||
                event.event_type == "GROUP_COMPLETION") {
                const auto index_ready = ensure_admission_scope_index_ready();
                if (index_ready.kind != StorageResultKind::APPLIED) return index_ready;
            }
            const auto encoded = detail::journal_to_json(event).dump();
            const auto existing = m_storage.m_journal.find(event.idempotency_key, m_transaction);
            if (existing) {
                return existing->compare(encoded) == 0
                    ? StorageResult{StorageResultKind::DUPLICATE, {}}
                    : fail({StorageResultKind::CONFLICT, "journal idempotency payload conflict"});
            }
            const auto event_key = std::to_string(event.event_id);
            if (m_storage.m_journal_ids.find(event_key, m_transaction)) {
                return fail({StorageResultKind::CONFLICT, "journal event id already exists"});
            }
            const auto sequence = advance_journal_sequence(event.event_id);
            if (sequence.kind != StorageResultKind::APPLIED) return sequence;
            m_storage.m_journal.insert(event.idempotency_key, encoded, m_transaction);
            m_storage.m_journal_ids.insert(event_key, event.idempotency_key, m_transaction);
            if (event.event_type == "EXECUTION_OPERATION") {
                const auto indexed = sync_operation_scope_index(event);
                if (indexed.kind != StorageResultKind::APPLIED) return indexed;
            }
            return sync_recovery_journal(event);
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

public:
    StorageResult put_intent(const TradeIntent& intent) {
        if (!intent.valid()) return fail({StorageResultKind::INVALID_ARGUMENT, "invalid intent"});
        const nlohmann::json encoded = {
            {"schema_version", trading_storage_schema_version}, {"intent", nlohmann::json(intent)}};
        return put_immutable(m_storage.m_intents, std::to_string(intent.intent_id), encoded.dump());
    }

    /// \brief Rechecks risk-scope admission inside this write transaction.
    ///
    /// The caller-side readiness projection is useful for diagnostics, but it
    /// cannot close a TOCTOU window by itself. This check observes the same
    /// MDBX writer snapshot that will receive the preparation. An existing
    /// group may be replayed; another group sharing the scope is blocked.
    StorageResult validate_admission_scopes(
        const std::set<std::uint64_t>& risk_scopes,
        ExecutionGroupId replay_group_id = 0) {
        if (risk_scopes.empty()) return {StorageResultKind::APPLIED, {}};
        try {
            const auto ready = ensure_admission_scope_index_ready();
            if (ready.kind != StorageResultKind::APPLIED) return ready;
            for (const auto risk_scope_id : risk_scopes) {
                const auto bounds = detail::admission_scope_index_bounds(risk_scope_id);
                const auto entries = m_storage.m_admission_scope_index.range<std::vector>(
                    bounds.first, bounds.second, m_transaction);
                for (const auto& entry : entries) {
                    ++m_admission_scope_index_visits;
                    if (entry.first.rfind(bounds.first, 0) != 0) {
                        return fail({StorageResultKind::STORAGE_ERROR,
                                     "admission scope index contains an invalid key"});
                    }
                    const auto projection = nlohmann::json::parse(entry.second);
                    if (projection.value("schema_version", std::uint32_t{0}) !=
                        trading_storage_schema_version) {
                        return fail({StorageResultKind::UNSUPPORTED_SCHEMA,
                                     "unsupported admission scope index schema"});
                    }
                    const auto kind = projection.value("kind", std::string{});
                    if (kind == "GATE") {
                        return fail({StorageResultKind::INVALID_STATE,
                                     "risk scope is blocked by a durable gate"});
                    }
                    if ((kind != "RESERVATION" && kind != "OPERATION") ||
                        projection.value("group_id", ExecutionGroupId{0}) == 0) {
                        return fail({StorageResultKind::STORAGE_ERROR,
                                     "admission scope index has invalid projection identity"});
                    }
                    if (projection.value("group_id", ExecutionGroupId{0}) != replay_group_id) {
                        return fail({StorageResultKind::INVALID_STATE,
                                     "risk scope became blocked during admission"});
                    }
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Allocates the next durable identifier inside this transaction.
    SequenceResult next_id(const std::string& sequence_name) {
        if (sequence_name.empty()) return fail_sequence("sequence name is empty");
        try {
            const auto current = m_storage.m_sequences.find(sequence_name, m_transaction);
            std::size_t parsed_length = 0;
            const auto next = current
                ? std::stoull(*current, &parsed_length)
                : std::uint64_t{1};
            if (current && parsed_length != current->size()) {
                return fail_sequence("durable identifier sequence is malformed");
            }
            if (next == 0 || next == (std::numeric_limits<std::uint64_t>::max)()) {
                return fail_sequence("durable identifier sequence exhausted");
            }
            auto candidate = next;
            if (sequence_name == "settlement") {
                if (candidate >= external_settlement_namespace_bit) {
                    return fail_sequence("local settlement namespace exhausted");
                }
                // put_settlement() maintains this high-water mark atomically.
                // A missing sequence on a non-empty legacy table requires the
                // explicit rebuild_settlement_sequence() maintenance pass;
                // ordinary allocation must never scan the full history.
                if (!current && !m_storage.m_settlements.empty(m_transaction)) {
                    return fail_sequence(
                        "settlement sequence requires explicit rebuild");
                }
                if (m_storage.m_settlements.find(
                        std::to_string(candidate), m_transaction)) {
                    return fail_sequence(
                        "settlement sequence collides; rebuild is required");
                }
            }
            if (candidate == (std::numeric_limits<std::uint64_t>::max)()) {
                return fail_sequence("durable identifier sequence exhausted");
            }
            m_storage.m_sequences.insert_or_assign(
                sequence_name, std::to_string(candidate + 1), m_transaction);
            return {StorageResultKind::APPLIED, candidate, {}};
        } catch (const std::exception& error) {
            m_failed = true;
            return {StorageResultKind::STORAGE_ERROR, 0, error.what()};
        }
    }

    /// \brief Rebuilds the settlement high-water mark for legacy databases.
    ///
    /// This is an explicit maintenance operation. Normal SettlementId
    /// allocation remains O(1) and never scans historical settlement facts.
    StorageResult rebuild_settlement_sequence() {
        try {
            std::vector<std::pair<std::string, std::string>> settlements;
            m_storage.m_settlements.load(settlements, m_transaction);
            std::uint64_t maximum = 0;
            for (const auto& entry : settlements) {
                std::size_t length = 0;
                const auto used = std::stoull(entry.first, &length);
                if (length != entry.first.size() || used == 0) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "settlement identity is malformed"});
                }
                if (used < external_settlement_namespace_bit && used > maximum) {
                    maximum = used;
                }
            }
            const auto local_maximum = external_settlement_namespace_bit - 1;
            const auto rebuilt_next = maximum == local_maximum
                ? external_settlement_namespace_bit : maximum + 1;
            const auto current = m_storage.m_sequences.find("settlement", m_transaction);
            std::uint64_t next = rebuilt_next;
            if (current) {
                std::size_t length = 0;
                const auto existing_next = std::stoull(*current, &length);
                if (length != current->size() || existing_next == 0) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "settlement identifier sequence is malformed"});
                }
                // A previous maintenance run may have included external IDs.
                // Repair that invalid local counter from local facts only.
                if (existing_next < external_settlement_namespace_bit &&
                    existing_next > next) {
                    next = existing_next;
                }
            }
            m_storage.m_sequences.insert_or_assign(
                "settlement", std::to_string(next), m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Rebuilds the admission-scope projection from canonical facts.
    ///
    /// This is an explicit maintenance operation for databases created before
    /// `ts_admission_scope_index` existed. Normal admissions never scan the
    /// journal or reservation history and never perform this rebuild.
    StorageResult rebuild_admission_scope_index() {
        try {
            std::vector<std::pair<std::string, std::string>> current;
            m_storage.m_admission_scope_index.load(current, m_transaction);
            for (const auto& entry : current) {
                m_storage.m_admission_scope_index.erase(entry.first, m_transaction);
            }
            m_storage.m_admission_scope_index.insert_or_assign(
                detail::admission_scope_index_marker,
                detail::admission_scope_index_schema().dump(),
                m_transaction);

            std::vector<std::pair<std::string, std::string>> encoded_reservations;
            m_storage.m_reservations.load(encoded_reservations, m_transaction);
            m_reservation_history_visits += encoded_reservations.size();
            for (const auto& entry : encoded_reservations) {
                const auto reservation = detail::reservation_from_json(
                    nlohmann::json::parse(entry.second));
                if (!valid_schema(reservation.schema_version) || !reservation.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "cannot rebuild admission index from invalid reservation"});
                }
                if (auto result = sync_reservation_scope_index(std::nullopt, reservation);
                    result.kind != StorageResultKind::APPLIED) return result;
            }

            std::vector<std::pair<std::string, std::string>> encoded_journal;
            m_storage.m_journal.load(encoded_journal, m_transaction);
            std::map<std::string, JournalEvent> latest_operations;
            std::vector<JournalEvent> completions;
            for (const auto& entry : encoded_journal) {
                const auto event = detail::journal_from_json(
                    nlohmann::json::parse(entry.second));
                if (event.event_type == "EXECUTION_OPERATION") {
                    const auto current = latest_operations.find(event.aggregate_id);
                    if (current == latest_operations.end() ||
                        current->second.state_revision < event.state_revision) {
                        latest_operations[event.aggregate_id] = event;
                    }
                } else if (event.event_type == "GROUP_COMPLETION") {
                    completions.push_back(event);
                }
            }
            for (const auto& entry : latest_operations) {
                if (auto result = sync_operation_scope_index(entry.second);
                    result.kind != StorageResultKind::APPLIED) return result;
            }
            for (const auto& completion : completions) {
                if (auto result = clear_group_scope_index(completion);
                    result.kind != StorageResultKind::APPLIED) return result;
            }

            std::vector<std::pair<std::string, std::string>> encoded_gates;
            m_storage.m_risk_scope_gates.load(encoded_gates, m_transaction);
            for (const auto& entry : encoded_gates) {
                const auto gate = detail::risk_scope_gate_from_json(
                    nlohmann::json::parse(entry.second));
                if (!gate.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "cannot rebuild admission index from invalid gate"});
                }
                if (auto result = index_scope_gate(gate);
                    result.kind != StorageResultKind::APPLIED) return result;
            }
            m_rebuilt_admission_scope_index = true;
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

private:
    StorageResult bind_risk_scope_identity(const ReservationRecord& reservation) {
        try {
            const auto key = detail::risk_scope_identity_key(reservation.risk_scope_id);
            ++m_risk_scope_identity_checks;
            const auto existing = m_storage.m_admission_scope_index.find(key, m_transaction);
            if (existing) {
                const auto document = nlohmann::json::parse(*existing);
                if (document.at("schema_version") != trading_storage_schema_version) {
                    return fail({StorageResultKind::UNSUPPORTED_SCHEMA,
                                 "unsupported risk-scope identity schema"});
                }
                const auto& kind = document.at("risk_scope_kind");
                if (!kind.is_number_integer() ||
                    (kind != static_cast<int>(RiskScopeKind::ACCOUNT) &&
                     kind != static_cast<int>(RiskScopeKind::STRATEGY) &&
                     kind != static_cast<int>(RiskScopeKind::GROUP))) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "invalid risk-scope identity kind"});
                }
                if (kind != static_cast<int>(reservation.risk_scope_kind)) {
                    return fail({StorageResultKind::INVALID_STATE,
                                 "risk scope ID is reused across RiskScopeKind values"});
                }
            } else {
                // The claim and reservation share the MDBX writer transaction.
                m_storage.m_admission_scope_index.insert(key,
                    nlohmann::json{{"schema_version", trading_storage_schema_version},
                                   {"risk_scope_kind", static_cast<int>(reservation.risk_scope_kind)}}.dump(),
                    m_transaction);
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    friend class TradingSystemStorage;

    /// \brief Compares a full rebuild with the index, then rolls it back.
    /// \details Maintenance only. No repaired entries are committed by audit.
    StorageResult audit_admission_scope_index() {
        try {
            std::vector<std::pair<std::string, std::string>> actual_entries;
            m_storage.m_admission_scope_index.load(actual_entries, m_transaction);
            std::map<std::string, std::string> actual(
                actual_entries.begin(), actual_entries.end());
            const bool new_database = actual.empty() &&
                m_storage.m_journal.empty(m_transaction) &&
                m_storage.m_rosters.empty(m_transaction) &&
                m_storage.m_reservations.empty(m_transaction) &&
                m_storage.m_risk_scope_gates.empty(m_transaction);
            auto result = rebuild_admission_scope_index();
            if (result.kind == StorageResultKind::APPLIED) {
                std::vector<std::pair<std::string, std::string>> expected_entries;
                m_storage.m_admission_scope_index.load(expected_entries, m_transaction);
                const std::map<std::string, std::string> expected(
                    expected_entries.begin(), expected_entries.end());
                if (!new_database && actual != expected) {
                    result = {StorageResultKind::INVALID_STATE,
                              "admission scope index differs from canonical facts; rebuild required"};
                }
            }
            m_storage.m_admission_scope_index_verified =
                result.kind == StorageResultKind::APPLIED;
            rollback();
            return result;
        } catch (const std::exception& error) {
            m_storage.m_admission_scope_index_verified = false;
            rollback();
            return {StorageResultKind::STORAGE_ERROR, error.what()};
        }
    }

public:
    /// \brief Persists an account binding or its deactivated tombstone.
    ///
    /// A matching external identity may be represented by aliases only when
    /// it resolves to the same risk scope. Ambiguous scope reuse is rejected.
    StorageResult put_account(const AccountIdentityRecord& value) {
        if (!valid_schema(value.schema_version) || !value.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid account identity"});
        }
        try {
            std::vector<std::pair<std::string, std::string>> encoded;
            m_storage.m_accounts.load(encoded, m_transaction);
            for (const auto& entry : encoded) {
                const auto existing = detail::account_from_json(nlohmann::json::parse(entry.second));
                if (existing.account_id == value.account_id ||
                    value.external_identity.empty() ||
                    existing.external_identity != value.external_identity ||
                    existing.platform_type != value.platform_type ||
                    existing.realm != value.realm) {
                    continue;
                }
                if (existing.risk_scope_id != value.risk_scope_id) {
                    const auto lower = std::min(existing.risk_scope_id, value.risk_scope_id);
                    const auto upper = std::max(existing.risk_scope_id, value.risk_scope_id);
                    const auto conflict_id = "account-scope:" + std::to_string(lower) + ":" +
                                             std::to_string(upper) + ":" + value.external_identity;
                    const auto first_gate = persist_scope_gate(
                        value.risk_scope_id, existing.risk_scope_id, conflict_id);
                    if (first_gate.kind != StorageResultKind::APPLIED &&
                        first_gate.kind != StorageResultKind::DUPLICATE) return first_gate;
                    const auto second_gate = persist_scope_gate(
                        existing.risk_scope_id, value.risk_scope_id, conflict_id);
                    if (second_gate.kind != StorageResultKind::APPLIED &&
                        second_gate.kind != StorageResultKind::DUPLICATE) return second_gate;
                    return {StorageResultKind::CONFLICT,
                            "external account identity maps to another risk scope"};
                }
            }
            return put_revisioned(m_storage.m_accounts, std::to_string(value.account_id),
                                  detail::account_to_json(value).dump(),
                                  value.identity_revision, value.identity_revision == 0
                                      ? 0 : value.identity_revision - 1,
                                  "identity_revision");
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_roster(const ExecutionRosterRecord& roster) {
        if (!valid_schema(roster.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported roster schema"});
        }
        if (!valid_schema(roster.schema_version) || !roster.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid execution roster"});
        }
        const auto index_ready = ensure_admission_scope_index_ready();
        if (index_ready.kind != StorageResultKind::APPLIED) return index_ready;
        const auto result = put_immutable(
            m_storage.m_rosters, std::to_string(roster.group_id),
            detail::roster_to_json(roster).dump());
        if (result.kind == StorageResultKind::APPLIED ||
            result.kind == StorageResultKind::DUPLICATE) {
            m_touched_rosters.insert(roster.group_id);
        }
        return result;
    }

    StorageResult put_reservation(const ReservationRecord& value, std::uint64_t expected_revision) {
        if (!valid_schema(value.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported reservation schema"});
        }
        if (!valid_schema(value.schema_version) || !value.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid reservation"});
        }
        try {
            const auto existing = m_storage.m_reservations.find(
                std::to_string(value.reservation_id), m_transaction);
            if (existing) {
                const auto current = detail::reservation_from_json(
                    nlohmann::json::parse(*existing));
                if (!detail::same_reservation_identity(current, value)) {
                    return fail({StorageResultKind::CONFLICT,
                                 "reservation immutable identity changed"});
                }
            }
            const auto index_ready = ensure_admission_scope_index_ready();
            if (index_ready.kind != StorageResultKind::APPLIED) return index_ready;
            const auto result = put_revisioned(
                m_storage.m_reservations, std::to_string(value.reservation_id),
                detail::reservation_to_json(value).dump(),
                value.state_revision, expected_revision);
            if (result.kind == StorageResultKind::APPLIED ||
                result.kind == StorageResultKind::DUPLICATE) {
                const auto indexed = sync_reservation_scope_index(
                    existing ? std::optional<ReservationRecord>(
                        detail::reservation_from_json(nlohmann::json::parse(*existing)))
                             : std::nullopt,
                    value);
                if (indexed.kind != StorageResultKind::APPLIED) return indexed;
                m_touched_reservations.insert(value.reservation_id);
            }
            return result;
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_physical_trade(const PhysicalTradeRecord& value,
                                     std::uint64_t expected_revision) {
        if (!valid_schema(value.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported physical-trade schema"});
        }
        if (!value.valid()) return fail({StorageResultKind::INVALID_ARGUMENT, "invalid physical trade"});
        return put_revisioned(m_storage.m_physical_trades, std::to_string(value.trade_id),
                              detail::physical_trade_to_json(value).dump(),
                              value.state_revision, expected_revision);
    }

    StorageResult put_series(const SeriesCheckpoint& value, std::uint64_t expected_revision) {
        if (!valid_schema(value.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported series schema"});
        }
        if (!valid_schema(value.schema_version) || !detail::durable_record_valid(value)) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid series checkpoint"});
        }
        try {
            const auto key = std::to_string(value.series.series_id);
            const auto encoded = detail::checkpoint_to_json(value).dump();
            const auto existing = m_storage.m_series.find(key, m_transaction);
            if (existing) {
                const auto current = detail::checkpoint_from_json(nlohmann::json::parse(*existing));
                if (current.series.state_revision == value.series.state_revision &&
                    *existing == encoded) {
                    return {StorageResultKind::DUPLICATE, {}};
                }
                if (current.series.state_revision != expected_revision) {
                    return fail({StorageResultKind::REVISION_CONFLICT, "stale durable series revision"});
                }
                if (expected_revision == (std::numeric_limits<std::uint64_t>::max)() ||
                    value.series.state_revision != expected_revision + 1) {
                    return fail({StorageResultKind::INVALID_ARGUMENT,
                                 "series revision must advance by one"});
                }
            } else if (expected_revision != 0 || value.series.state_revision != 0) {
                return fail({StorageResultKind::REVISION_CONFLICT, "missing durable series record"});
            }
            m_storage.m_series.insert_or_assign(key, encoded, m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Begins a series in the same transaction as execution preparation.
    /// \details Uses canonical progression, not a caller-fabricated waiting checkpoint.
    /// Only an identical still-waiting preparation may be replayed.
    StorageResult begin_prepared_series(const TradeIntent& intent,
                                       const ExecutionRosterRecord& roster,
                                       std::uint64_t expected_revision) {
        if (!intent.series_id || !roster.valid() || roster.intent_id != intent.intent_id ||
            roster.group_id != intent.execution_group.group_id ||
            roster.expected_members != intent.execution_group.expected_members) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid series preparation binding"});
        }
        try {
            const auto stored_roster = m_storage.m_rosters.find(
                std::to_string(roster.group_id), m_transaction);
            const auto stored_intent = m_storage.m_intents.find(
                std::to_string(intent.intent_id), m_transaction);
            if (!stored_roster || !stored_intent ||
                *stored_roster != detail::roster_to_json(roster).dump() ||
                *stored_intent != nlohmann::json{{"schema_version", trading_storage_schema_version},
                                               {"intent", nlohmann::json(intent)}}.dump()) {
                return fail({StorageResultKind::CONFLICT, "series preparation lacks durable intent/roster"});
            }
            const auto encoded = m_storage.m_series.find(
                std::to_string(intent.series_id), m_transaction);
            if (!encoded) return fail({StorageResultKind::NOT_FOUND, "series checkpoint is missing"});
            auto checkpoint = detail::checkpoint_from_json(nlohmann::json::parse(*encoded));
            if (!detail::durable_record_valid(checkpoint)) {
                return fail({StorageResultKind::INVALID_STATE, "invalid durable series checkpoint"});
            }
            if (expected_revision != (std::numeric_limits<std::uint64_t>::max)() &&
                checkpoint.series.state_revision == expected_revision + 1 &&
                checkpoint.status == SeriesStatus::WAITING_OUTCOME &&
                checkpoint.current_intent_id == intent.intent_id &&
                checkpoint.current_group_id == roster.group_id &&
                checkpoint.series.origin_signal_id == intent.origin_signal_id &&
                intent.series_step >= 0 &&
                checkpoint.current_step == static_cast<std::uint32_t>(intent.series_step) &&
                std::find(checkpoint.used_intent_keys.begin(), checkpoint.used_intent_keys.end(),
                          intent.idempotency_key) != checkpoint.used_intent_keys.end()) {
                return {StorageResultKind::DUPLICATE, {}};
            }
            if (checkpoint.series.state_revision != expected_revision) {
                return fail({StorageResultKind::REVISION_CONFLICT, "stale series preparation revision"});
            }
            if (checkpoint.status != SeriesStatus::ACTIVE) {
                return fail({StorageResultKind::INVALID_STATE, "series is not idle"});
            }
            const auto currency = roster.members.front().stake.currency;
            const auto precision = roster.members.front().stake.precision;
            std::vector<std::uint64_t> trade_ids;
            for (const auto& member : roster.members) {
                if (member.stake.currency != currency ||
                    member.stake.precision != precision) {
                    return fail({StorageResultKind::INVALID_ARGUMENT,
                                 "series preparation requires a single valuation currency"});
                }
                trade_ids.push_back(member.trade_id);
            }
            SeriesSnapshot before{checkpoint.series, checkpoint.status,
                checkpoint.current_intent_id, checkpoint.current_group_id,
                checkpoint.current_step, checkpoint.current_outcome};
            SeriesProgression owner(checkpoint.series);
            if (owner.hydrate(before, {}, checkpoint.receipts,
                    {checkpoint.used_intents.begin(), checkpoint.used_intents.end()},
                    {checkpoint.used_intent_keys.begin(), checkpoint.used_intent_keys.end()}) !=
                    ProgressionResult::APPLIED ||
                owner.begin(intent, trade_ids, currency, precision, expected_revision) !=
                    ProgressionResult::APPLIED) {
                return fail({StorageResultKind::INVALID_STATE, "canonical series begin rejected preparation"});
            }
            const auto waiting = owner.snapshot();
            checkpoint.series = waiting.series;
            checkpoint.status = waiting.status;
            checkpoint.current_intent_id = waiting.current_intent_id;
            checkpoint.current_group_id = waiting.current_group_id;
            checkpoint.current_step = waiting.current_step;
            checkpoint.current_outcome = waiting.outcome;
            checkpoint.used_intents.push_back(intent.intent_id);
            checkpoint.used_intent_keys.push_back(intent.idempotency_key);
            return put_series(checkpoint, expected_revision);
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_money_management(const MoneyManagementStateRecord& value,
                                       std::uint64_t expected_revision) {
        if (!valid_schema(value.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported money-management schema"});
        }
        if (!valid_schema(value.schema_version) || !value.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid money-management state"});
        }
        return put_revisioned(m_storage.m_mm_state, value.module_instance_id,
                              detail::mm_to_json(value).dump(), value.state_revision, expected_revision);
    }

    StorageResult put_settlement(const SettlementRecord& value) {
        if (!valid_schema(value.schema_version)) {
            return fail({StorageResultKind::UNSUPPORTED_SCHEMA, "unsupported settlement schema"});
        }
        if (!valid_schema(value.schema_version) || !value.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid settlement record"});
        }
        try {
            const auto current = m_storage.m_sequences.find("settlement", m_transaction);
            std::size_t parsed_length = 0;
            const auto current_next = current
                ? std::stoull(*current, &parsed_length) : std::uint64_t{1};
            if (current && parsed_length != current->size()) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "settlement identifier sequence is malformed"});
            }
            if (current_next == 0) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "settlement identifier sequence is invalid"});
            }
            const auto settlement_id = value.settlement.settlement_id;
            const auto required_next = settlement_id ==
                (std::numeric_limits<std::uint64_t>::max)()
                ? settlement_id : settlement_id + 1;
            const bool external_namespace =
                (settlement_id & external_settlement_namespace_bit) != 0;
            if (!external_namespace && (!current || current_next < required_next)) {
                m_storage.m_sequences.insert_or_assign(
                    "settlement", std::to_string(required_next), m_transaction);
            } else if (external_namespace && !current && m_storage.m_settlements.empty(m_transaction)) {
                // A fresh external-first store still needs its independent local sequence.
                m_storage.m_sequences.insert_or_assign("settlement", "1", m_transaction);
            }
            const auto written = put_immutable(
                m_storage.m_settlements, std::to_string(settlement_id),
                detail::settlement_record_to_json(value).dump());
            if (!written.succeeded()) return written;
            const auto indexed = sync_recovery_settlement(value);
            return indexed.succeeded() ? written : indexed;
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Rebuilds the derived group index from canonical settlement facts.
    ///
    /// This is an explicit maintenance/recovery operation. Normal settlement
    /// writes update the index in the same Unit of Work and do not scan history.
    StorageResult rebuild_group_settlement_index() {
        try {
            std::vector<std::pair<std::string, std::string>> encoded;
            m_storage.m_settlements.load(encoded, m_transaction);
            std::map<std::string, std::string> expected;
            for (const auto& entry : encoded) {
                const auto record = detail::settlement_record_from_json(
                    nlohmann::json::parse(entry.second));
                if (!record.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "cannot rebuild index from invalid settlement"});
                }
                const auto key = std::to_string(record.settlement.execution_group_id) + ":" +
                                 std::to_string(record.settlement.settlement_id);
                expected[key] = std::to_string(record.settlement.settlement_id);
            }

            std::vector<std::pair<std::string, std::string>> current;
            m_storage.m_group_settlement_index.load(current, m_transaction);
            for (const auto& entry : current) {
                const auto expected_entry = expected.find(entry.first);
                if (expected_entry == expected.end() || expected_entry->second != entry.second) {
                    m_storage.m_group_settlement_index.erase(entry.first, m_transaction);
                }
            }
            for (const auto& entry : expected) {
                const auto existing = m_storage.m_group_settlement_index.find(
                    entry.first, m_transaction);
                if (!existing) {
                    m_storage.m_group_settlement_index.insert(
                        entry.first, entry.second, m_transaction);
                } else if (*existing != entry.second) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "group settlement index rebuild conflict"});
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_valuation_resolution(const ValuationResolutionRecord& value) {
        if (!valid_schema(value.schema_version) || !value.valid()) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid valuation resolution"});
        }
        return put_immutable(m_storage.m_valuation_resolutions,
                             std::to_string(value.settlement_id),
                             detail::valuation_resolution_to_json(value).dump());
    }

    /// \brief Records one physical settlement without advancing logical state.
    StorageResult record_physical_settlement(const SettlementTransition& transition) {
        if (!transition.settlement.valid() || transition.journal.event_id == 0 ||
            transition.journal.idempotency_key.empty() || !transition.physical_trade) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid physical settlement transition"});
        }
        if (transition.settlement.settlement.evidence == ExecutionEvidence::NOT_EXECUTED_PROVEN &&
            transition.physical_trade->lifecycle_state != "REJECTED") {
            return fail({StorageResultKind::INVALID_ARGUMENT, "proven failed-open requires rejected physical state"});
        }
        if (transition.logical_currency != CurrencyType::UNKNOWN && transition.settlement.valuation &&
            (transition.settlement.valuation->source != transition.settlement.native_profit.currency ||
             transition.settlement.valuation->target != transition.logical_currency)) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "valuation fact does not match native and logical currencies"});
        }
        try {
            const auto physical_binding = validate_physical_bindings(transition);
            if (physical_binding.kind != StorageResultKind::APPLIED) return physical_binding;

            auto persisted = transition.settlement;
            const auto target = transition.logical_currency == CurrencyType::UNKNOWN
                ? persisted.native_profit.currency : transition.logical_currency;
            persisted.logical_outcome_ready =
                persisted.settlement.evidence == ExecutionEvidence::NOT_EXECUTED_PROVEN ||
                persisted.native_profit.currency == target ||
                (persisted.valuation && persisted.valuation->fresh &&
                 detail::convert_money(persisted.native_profit, *persisted.valuation, target).has_value());

            const auto key = std::to_string(persisted.settlement.settlement_id);
            const auto existing = m_storage.m_settlements.find(key, m_transaction);
            if (existing) {
                if (*existing != detail::settlement_record_to_json(persisted).dump()) {
                    return fail({StorageResultKind::CONFLICT, "settlement payload conflict"});
                }
                const auto existing_physical = m_storage.m_physical_trades.find(
                    std::to_string(transition.physical_trade->trade_id), m_transaction);
                if (!existing_physical ||
                    *existing_physical != detail::physical_trade_to_json(
                        *transition.physical_trade).dump()) {
                    return fail({StorageResultKind::CONFLICT,
                                 "physical trade payload conflicts with durable identity"});
                }
                const auto index = index_settlement(persisted.settlement);
                if (index.kind != StorageResultKind::APPLIED &&
                    index.kind != StorageResultKind::DUPLICATE) return index;
                return {StorageResultKind::DUPLICATE, {}};
            }

            const auto terminal = terminal_settlement_for_member(
                persisted.settlement.trade_id, persisted.settlement.execution_group_id);
            if (terminal.kind != StorageResultKind::APPLIED &&
                terminal.kind != StorageResultKind::NOT_FOUND) {
                return fail({terminal.kind, terminal.message});
            }
            if (terminal.found() &&
                (persisted.settlement.evidence == ExecutionEvidence::NOT_EXECUTED_PROVEN ||
                 terminal.value->settlement.evidence == ExecutionEvidence::NOT_EXECUTED_PROVEN)) {
                auto canonical = persisted;
                canonical.settlement.settlement_id = terminal.value->settlement.settlement_id;
                if (!same_terminal_evidence(persisted.settlement, terminal.value->settlement) ||
                    detail::settlement_record_to_json(canonical) !=
                        detail::settlement_record_to_json(*terminal.value)) {
                    return fail({StorageResultKind::CONFLICT, "conflicting failed-open terminal evidence"});
                }
                const auto physical = m_storage.m_physical_trades.find(
                    std::to_string(transition.physical_trade->trade_id), m_transaction);
                if (!physical || *physical != detail::physical_trade_to_json(*transition.physical_trade).dump()) {
                    return fail({StorageResultKind::CONFLICT, "conflicting failed-open physical fact"});
                }
                return {StorageResultKind::DUPLICATE, {}};
            }

            const auto journal_result = append_journal(transition.journal);
            if (journal_result.kind != StorageResultKind::APPLIED) return journal_result;
            const auto settlement_result = put_settlement(persisted);
            if (settlement_result.kind != StorageResultKind::APPLIED) return settlement_result;
            const auto index = index_settlement(persisted.settlement);
            if (index.kind != StorageResultKind::APPLIED && index.kind != StorageResultKind::DUPLICATE) return index;
            const auto physical_result = put_physical_trade(
                *transition.physical_trade, transition.expected_physical_trade_revision);
            if (physical_result.kind != StorageResultKind::APPLIED) return physical_result;
            const auto notification = append_notification(transition.journal,
                "PHYSICAL_SETTLEMENT_CONFIRMED", nlohmann::json{
                    {"settlement", detail::settlement_record_to_json(persisted)},
                    {"physical_trade", detail::physical_trade_to_json(*transition.physical_trade)}});
            if (!notification.succeeded()) return notification;
            return persisted.logical_outcome_ready
                ? StorageResult{StorageResultKind::APPLIED, {}}
                : StorageResult{StorageResultKind::PENDING_VALUATION,
                                "native settlement stored; valuation is missing or stale"};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Applies logical group projections after physical facts exist.
    StorageResult apply_group_completion_atomic(const SettlementTransition& transition) {
        if (!transition.settlement.valid() || !transition.series || !transition.reservation ||
            !transition.money_management || transition.logical_currency == CurrencyType::UNKNOWN) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "logical group completion requires all projections"});
        }
        try {
            const auto stored = m_storage.m_settlements.find(
                std::to_string(transition.settlement.settlement.settlement_id), m_transaction);
            if (!stored) return fail({StorageResultKind::NOT_FOUND, "physical settlement is missing"});
            const auto persisted = detail::settlement_record_from_json(nlohmann::json::parse(*stored));
            if (!persisted.valid() || !(persisted.settlement == transition.settlement.settlement)) {
                return fail({StorageResultKind::CONFLICT, "logical completion settlement conflicts with physical fact"});
            }
            const auto completion_key = transition.completion_journal
                ? transition.completion_journal->idempotency_key
                : transition.journal.idempotency_key + ":logical";
            if (completion_key.empty()) {
                return fail({StorageResultKind::INVALID_ARGUMENT,
                             "logical completion idempotency key is empty"});
            }
            SettlementTransition checked = transition;
            if (!checked.physical_trade) {
                const auto physical = m_storage.m_physical_trades.find(
                    std::to_string(transition.settlement.settlement.trade_id), m_transaction);
                if (!physical) return fail({StorageResultKind::NOT_FOUND, "physical trade is missing"});
                checked.physical_trade = detail::physical_trade_from_json(nlohmann::json::parse(*physical));
            }
            ExecutionGroupAggregator aggregate;
            const auto aggregate_result = build_group_aggregate(
                transition.settlement.settlement.execution_group_id,
                transition.logical_currency, aggregate);
            if (aggregate_result.kind != StorageResultKind::APPLIED) return aggregate_result;
            const auto outcome = aggregate.outcome();
            if (!outcome.final || !outcome.all_members_terminal ||
                outcome.aggregation_status != AggregationStatus::READY) {
                return fail({StorageResultKind::INVALID_STATE,
                             "logical completion requires a terminal valued group"});
            }
            if (!detail::same_group_outcome(outcome, transition.series->current_outcome)) {
                return fail({StorageResultKind::CONFLICT,
                             "logical outcome does not match authoritative group aggregate"});
            }
            auto completion = transition.completion_journal;
            if (!completion) {
                const auto existing = m_storage.m_journal.find(completion_key, m_transaction);
                completion = transition.journal;
                if (existing) {
                    completion->event_id = detail::journal_from_json(
                        nlohmann::json::parse(*existing)).event_id;
                } else {
                    const auto sequence = next_journal_event_id();
                    if (sequence.kind != StorageResultKind::APPLIED) {
                        return fail({sequence.kind, sequence.message});
                    }
                    completion->event_id = sequence.value;
                }
                completion->event_type = "GROUP_COMPLETION";
                completion->aggregate_id = "group:" +
                    std::to_string(transition.settlement.settlement.execution_group_id);
                completion->state_revision = transition.series->series.state_revision;
                completion->idempotency_key = transition.journal.idempotency_key + ":logical";
                completion->payload = detail::group_outcome_to_json(outcome);
            } else if (completion->idempotency_key == transition.journal.idempotency_key) {
                return fail({StorageResultKind::INVALID_ARGUMENT,
                             "physical and logical idempotency identities must differ"});
            }
            if (completion->event_type != "GROUP_COMPLETION" ||
                completion->aggregate_id != "group:" +
                    std::to_string(transition.settlement.settlement.execution_group_id) ||
                completion->state_revision != transition.series->series.state_revision ||
                completion->payload != detail::group_outcome_to_json(outcome)) {
                return fail({StorageResultKind::CONFLICT,
                             "logical completion journal payload conflicts with aggregate"});
            }
            const auto journal_result = append_journal_validated(*completion);
            if (journal_result.kind == StorageResultKind::DUPLICATE) return journal_result;
            if (journal_result.kind != StorageResultKind::APPLIED) return journal_result;

            const auto bindings = validate_terminal_bindings(checked);
            if (bindings.kind != StorageResultKind::APPLIED) return bindings;
            const auto progression = validate_series_progression(checked);
            if (progression.kind != StorageResultKind::APPLIED) return progression;

            if (auto result = put_series(*transition.series, transition.expected_series_revision);
                result.kind != StorageResultKind::APPLIED) return result;
            if (auto result = put_reservation(*transition.reservation,
                                               transition.expected_reservation_revision);
                result.kind != StorageResultKind::APPLIED) return result;
            if (auto result = put_group_reservations(transition);
                result.kind != StorageResultKind::APPLIED) return result;
            if (auto result = put_money_management(*transition.money_management,
                                                   transition.expected_money_management_revision);
                result.kind != StorageResultKind::APPLIED) return result;
            if (auto result = clear_group_scope_index(*completion);
                result.kind != StorageResultKind::APPLIED) return result;
            // Reference immutable canonical roster/evidence, not a copy of growing series history.
            const auto roster_bytes = m_storage.m_rosters.find(
                std::to_string(persisted.settlement.execution_group_id), m_transaction);
            const auto notification = append_notification(*completion, "EXECUTION_GROUP_COMPLETED",
                nlohmann::json{{"group_id", persisted.settlement.execution_group_id},
                    {"intent_id", persisted.settlement.intent_id}, {"outcome", completion->payload},
                    {"roster_key", std::to_string(persisted.settlement.execution_group_id)},
                    {"roster_digest", detail::notifications::digest(*roster_bytes)},
                    {"terminal_evidence_index", std::to_string(persisted.settlement.execution_group_id)},
                    {"series_id", transition.series->series.series_id},
                    {"series_revision", transition.series->series.state_revision},
                    {"mm_instance_id", transition.money_management->module_instance_id},
                    {"mm_revision", transition.money_management->state_revision}});
            if (!notification.succeeded()) return notification;
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Convenience operation that records physical evidence and then
    /// performs a separately idempotent logical completion.
    StorageResult apply_settlement_atomic(const SettlementTransition& transition) {
        const bool has_logical = transition.series || transition.reservation ||
                                 transition.money_management || !transition.group_reservations.empty() ||
                                 !transition.group_reservation_bindings.empty();
        if (has_logical && (!transition.series || !transition.reservation || !transition.money_management)) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "logical settlement requires all logical projections"});
        }
        const auto physical = record_physical_settlement(transition);
        if (physical.kind != StorageResultKind::APPLIED &&
            physical.kind != StorageResultKind::DUPLICATE &&
            physical.kind != StorageResultKind::PENDING_VALUATION) return physical;
        if (!has_logical) return physical;
        if (physical.kind == StorageResultKind::DUPLICATE) {
            try {
                if (!m_storage.m_settlements.find(
                        std::to_string(transition.settlement.settlement.settlement_id), m_transaction)) {
                    return physical; // A new receipt ID did not create a second failed-open fact.
                }
            } catch (const std::exception& error) {
                return fail({StorageResultKind::STORAGE_ERROR, error.what()});
            }
        }
        return apply_group_completion_atomic(transition);
    }

    /// \brief Persists one immutable valuation fact without requiring group completion.
    StorageResult record_valuation_resolution_atomic(const ValuationTransition& transition) {
        if (transition.settlement_id == 0 || transition.journal.event_id == 0 ||
            transition.journal.idempotency_key.empty() ||
            transition.logical_currency == CurrencyType::UNKNOWN ||
            !transition.valuation.valid() || !transition.valuation.fresh) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid valuation transition"});
        }
        try {
            const auto native_encoded = m_storage.m_settlements.find(
                std::to_string(transition.settlement_id), m_transaction);
            if (!native_encoded) return fail({StorageResultKind::NOT_FOUND, "native settlement is missing"});
            const auto native = detail::settlement_record_from_json(nlohmann::json::parse(*native_encoded));
            if (!native.valid() || native.logical_outcome_ready ||
                native.native_profit.currency == transition.logical_currency ||
                transition.valuation.source != native.native_profit.currency ||
                transition.valuation.target != transition.logical_currency) {
                return fail({StorageResultKind::INVALID_STATE, "settlement is not pending valuation"});
            }
            if (transition.physical_trade) {
                const auto physical_binding = validate_physical_bindings(
                    SettlementTransition{transition.journal, native, std::nullopt,
                                          transition.physical_trade, transition.reservation,
                                          std::nullopt, 0, 0, 0, 0, transition.logical_currency});
                if (physical_binding.kind != StorageResultKind::APPLIED) return physical_binding;
            }

            const auto logical_profit = detail::convert_money(
                native.native_profit, transition.valuation, transition.logical_currency);
            if (!logical_profit) {
                return fail({StorageResultKind::INVALID_ARGUMENT,
                             "valuation cannot represent the native settlement"});
            }
            const ValuationResolutionRecord resolution{
                transition.settlement_id, transition.valuation, *logical_profit,
                transition.logical_currency, 0, transition.journal.idempotency_key,
                trading_storage_schema_version};
            const auto encoded_resolution = detail::valuation_resolution_to_json(resolution).dump();
            const auto existing = m_storage.m_valuation_resolutions.find(
                std::to_string(transition.settlement_id), m_transaction);
            if (existing) {
                if (*existing == encoded_resolution) return {StorageResultKind::DUPLICATE, {}};
                return fail({StorageResultKind::CONFLICT, "valuation resolution payload conflict"});
            }

            const auto journal_result = append_journal(transition.journal);
            if (journal_result.kind != StorageResultKind::APPLIED) return journal_result;
            const auto written = put_immutable(m_storage.m_valuation_resolutions,
                                 std::to_string(resolution.settlement_id), encoded_resolution);
            if (!written.succeeded()) return written;
            return sync_recovery_valuation(resolution.settlement_id);
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    /// \brief Records one valuation, then attempts the independent group completion.
    StorageResult resolve_pending_valuation_atomic(const ValuationTransition& transition) {
        const auto recorded = record_valuation_resolution_atomic(transition);
        if (recorded.kind != StorageResultKind::APPLIED &&
            recorded.kind != StorageResultKind::DUPLICATE) return recorded;
        if (!transition.series || !transition.physical_trade || !transition.reservation ||
            !transition.money_management) return recorded;

        try {
            ExecutionGroupAggregator aggregate;
            const auto aggregate_result = build_group_aggregate(
                transition.physical_trade->group_id, transition.logical_currency, aggregate);
            if (aggregate_result.kind == StorageResultKind::PENDING_VALUATION) {
                return {StorageResultKind::PENDING_VALUATION,
                        "valuation fact stored; another group contribution remains pending"};
            }
            if (aggregate_result.kind != StorageResultKind::APPLIED) return aggregate_result;
            const auto outcome = aggregate.outcome();
            if (!outcome.final || !outcome.all_members_terminal ||
                outcome.aggregation_status != AggregationStatus::READY ||
                !detail::same_group_outcome(outcome, transition.series->current_outcome)) {
                return fail({StorageResultKind::INVALID_ARGUMENT,
                             "valuation cannot deterministically reproduce logical outcome"});
            }

            SettlementTransition completion;
            const auto native_encoded = m_storage.m_settlements.find(
                std::to_string(transition.settlement_id), m_transaction);
            if (!native_encoded) return fail({StorageResultKind::NOT_FOUND, "native settlement is missing"});
            completion.journal = transition.journal;
            completion.settlement = detail::settlement_record_from_json(
                nlohmann::json::parse(*native_encoded));
            completion.series = transition.series;
            completion.physical_trade = transition.physical_trade;
            completion.reservation = transition.reservation;
            completion.money_management = transition.money_management;
            completion.logical_currency = transition.logical_currency;
            completion.expected_series_revision = transition.expected_series_revision;
            completion.expected_physical_trade_revision = transition.expected_physical_trade_revision;
            completion.expected_reservation_revision = transition.expected_reservation_revision;
            completion.expected_money_management_revision = transition.expected_money_management_revision;
            completion.group_reservations = transition.group_reservations;
            completion.expected_group_reservation_revisions = transition.expected_group_reservation_revisions;
            completion.group_reservation_bindings = transition.group_reservation_bindings;
            return apply_group_completion_atomic(completion);
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult commit() {
        if (m_closed) return {StorageResultKind::INVALID_STATE, "unit of work is closed"};
        if (m_failed) {
            rollback();
            return {StorageResultKind::INVALID_STATE, "unit of work was aborted after an operation failure"};
        }
        try {
            const auto bindings = validate_touched_roster_reservation_bindings();
            if (bindings.kind != StorageResultKind::APPLIED) {
                rollback();
                return bindings;
            }
            const auto sealed = seal_recovery_manifest();
            if (!sealed.succeeded()) { rollback(); return sealed; }
            m_transaction.commit();
            if (m_published_recovery_generation != 0)
                m_storage.m_verified_recovery_generation = m_published_recovery_generation;
            if (m_rebuilt_admission_scope_index) {
                m_storage.m_admission_scope_index_verified = true;
            }
            m_closed = true;
            m_write_lock.unlock();
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            m_failed = true;
            rollback();
            return {StorageResultKind::STORAGE_ERROR, error.what()};
        }
    }

    void rollback() noexcept {
        if (m_closed) return;
        try { m_transaction.rollback(); } catch (...) {}
        m_closed = true;
        if (m_write_lock.owns_lock()) m_write_lock.unlock();
    }

    /// \brief Returns the number of roster/reservation bindings checked by this Unit of Work.
    std::size_t roster_validation_checks() const noexcept {
        return m_roster_validation_checks;
    }

    /// \brief Index entries visited by scope validation and group cleanup.
    std::size_t admission_scope_index_visits() const noexcept {
        return m_admission_scope_index_visits;
    }

    /// \brief Persistent scope-identity point lookups in this Unit of Work.
    std::size_t risk_scope_identity_checks() const noexcept {
        return m_risk_scope_identity_checks;
    }

    /// \brief Canonical reservations loaded by explicit projection rebuilds.
    std::size_t reservation_history_visits() const noexcept {
        return m_reservation_history_visits;
    }

    /// \brief Allocates a journal event identity inside this Unit of Work.
    ///
    /// The allocation and the subsequent journal append share the same MDBX
    /// transaction. Callers must append the returned identity before commit.
    SequenceResult next_journal_event_id_for_append() {
        return next_journal_event_id();
    }

private:
    StorageResult advance_journal_sequence(std::uint64_t event_id) {
        if (event_id == (std::numeric_limits<std::uint64_t>::max)()) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "journal event id namespace is exhausted"});
        }
        try {
            constexpr const char* sequence_name = "journal_event";
            const auto current = m_storage.m_sequences.find(sequence_name, m_transaction);
            std::size_t parsed_length = 0;
            const auto next = current
                ? std::stoull(*current, &parsed_length)
                : std::uint64_t{1};
            if (current && (parsed_length != current->size() || next == 0)) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "journal event sequence is malformed"});
            }
            if (next <= event_id) {
                m_storage.m_sequences.insert_or_assign(
                    sequence_name, std::to_string(event_id + 1), m_transaction);
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    SequenceResult next_journal_event_id() {
        for (;;) {
            const auto sequence = next_id("journal_event");
            if (sequence.kind != StorageResultKind::APPLIED) return sequence;
            if (!m_storage.m_journal_ids.find(std::to_string(sequence.value), m_transaction)) {
                return sequence;
            }
        }
    }

    StorageResult validate_touched_roster_reservation_bindings() {
        try {
            for (const auto group_id : m_touched_rosters) {
                const auto encoded_roster = m_storage.m_rosters.find(
                    std::to_string(group_id), m_transaction);
                if (!encoded_roster) {
                    return fail({StorageResultKind::NOT_FOUND,
                                 "touched execution roster is missing"});
                }
                const auto roster = detail::roster_from_json(
                    nlohmann::json::parse(*encoded_roster));
                if (!roster.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "invalid execution roster bindings"});
                }
                for (const auto& binding : roster.reservation_bindings) {
                    ++m_roster_validation_checks;
                    const auto encoded_reservation = m_storage.m_reservations.find(
                        std::to_string(binding.reservation_id), m_transaction);
                    if (!encoded_reservation) {
                        return fail({StorageResultKind::INVALID_STATE,
                                     "execution roster reservation is missing"});
                    }
                    const auto reservation = detail::reservation_from_json(
                        nlohmann::json::parse(*encoded_reservation));
                    if (!reservation.valid() ||
                        !detail::reservation_matches_binding(reservation, binding, roster)) {
                        return fail({StorageResultKind::CONFLICT,
                                     "execution roster reservation binding conflicts"});
                    }
                }
            }

            for (const auto reservation_id : m_touched_reservations) {
                const auto encoded_reservation = m_storage.m_reservations.find(
                    std::to_string(reservation_id), m_transaction);
                if (!encoded_reservation) {
                    return fail({StorageResultKind::NOT_FOUND,
                                 "touched reservation is missing"});
                }
                const auto reservation = detail::reservation_from_json(
                    nlohmann::json::parse(*encoded_reservation));
                if (!reservation.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "invalid touched reservation"});
                }
                const auto encoded_roster = m_storage.m_rosters.find(
                    std::to_string(reservation.execution_group.group_id), m_transaction);
                if (!encoded_roster) continue;
                const auto roster = detail::roster_from_json(
                    nlohmann::json::parse(*encoded_roster));
                if (!roster.valid()) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "invalid execution roster bindings"});
                }
                const auto binding = std::find_if(
                    roster.reservation_bindings.begin(), roster.reservation_bindings.end(),
                    [reservation_id](const RosterReservationBinding& value) {
                        return value.reservation_id == reservation_id;
                    });
                if (binding == roster.reservation_bindings.end()) {
                    return fail({StorageResultKind::CONFLICT,
                                 "reservation is not bound by its execution roster"});
                }
                ++m_roster_validation_checks;
                if (!detail::reservation_matches_binding(reservation, *binding, roster)) {
                    return fail({StorageResultKind::CONFLICT,
                                 "execution roster reservation binding conflicts"});
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult persist_scope_gate(
        std::uint64_t risk_scope_id, std::uint64_t related_scope_id,
        const std::string& conflict_id) {
        RiskScopeGateRecord value{risk_scope_id, related_scope_id,
                                  RiskScopeGateState::BLOCKED, conflict_id, 0,
                                  trading_storage_schema_version};
        try {
            const auto index_ready = ensure_admission_scope_index_ready();
            if (index_ready.kind != StorageResultKind::APPLIED) return index_ready;
            const auto key = std::to_string(risk_scope_id);
            const auto existing = m_storage.m_risk_scope_gates.find(key, m_transaction);
            if (existing) {
                const auto current = detail::risk_scope_gate_from_json(
                    nlohmann::json::parse(*existing));
                if (current.valid() && detail::risk_scope_gate_to_json(current) ==
                        detail::risk_scope_gate_to_json(value)) {
                    return {StorageResultKind::DUPLICATE, {}};
                }
                return fail({StorageResultKind::CONFLICT,
                             "risk scope already has another durable conflict gate"});
            }
            m_storage.m_risk_scope_gates.insert(
                key, detail::risk_scope_gate_to_json(value).dump(), m_transaction);
            const auto indexed = index_scope_gate(value);
            if (indexed.kind != StorageResultKind::APPLIED) return indexed;
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult validate_physical_bindings(const SettlementTransition& transition) {
        if (!transition.physical_trade) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "physical trade projection is required"});
        }
        const auto roster_encoded = m_storage.m_rosters.find(
            std::to_string(transition.settlement.settlement.execution_group_id), m_transaction);
        if (!roster_encoded) {
            return fail({StorageResultKind::INVALID_STATE, "execution roster is missing"});
        }
        try {
            const auto roster = detail::roster_from_json(nlohmann::json::parse(*roster_encoded));
            if (!roster.valid() || roster.intent_id != transition.settlement.settlement.intent_id) {
                return fail({StorageResultKind::CONFLICT, "settlement does not match execution roster"});
            }
            const auto member = std::find_if(
                roster.members.begin(), roster.members.end(),
                [&transition](const RosterMemberRecord& value) {
                    return value.trade_id == transition.settlement.settlement.trade_id;
                });
            if (member == roster.members.end()) {
                return fail({StorageResultKind::CONFLICT, "settlement trade is not in execution roster"});
            }
            const auto& physical = *transition.physical_trade;
            if (physical.trade_id != member->trade_id || physical.intent_id != roster.intent_id ||
                physical.group_id != roster.group_id || physical.account_id != member->account_id ||
                physical.risk_scope_id != member->risk_scope_id) {
                return fail({StorageResultKind::CONFLICT, "physical trade binding conflicts with roster"});
            }
            if (transition.reservation) {
                const auto& reservation = *transition.reservation;
                if (reservation.intent_id != roster.intent_id ||
                    reservation.risk_scope_id != member->risk_scope_id) {
                    return fail({StorageResultKind::CONFLICT, "reservation binding conflicts with roster"});
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult build_group_aggregate(
        ExecutionGroupId group_id, CurrencyType target_currency,
        ExecutionGroupAggregator& aggregate,
        SettlementId excluded_settlement = 0,
        const ValuationResolutionRecord* resolution_override = nullptr,
        std::vector<TradeSettlement>* normalized_receipts = nullptr) {
        const auto roster_encoded = m_storage.m_rosters.find(
            std::to_string(group_id), m_transaction);
        if (!roster_encoded) {
            return fail({StorageResultKind::INVALID_STATE, "execution roster is missing"});
        }
        try {
            const auto roster = detail::roster_from_json(nlohmann::json::parse(*roster_encoded));
            if (!roster.valid()) return fail({StorageResultKind::STORAGE_ERROR, "invalid execution roster"});

            std::vector<SettlementRecord> records;
            const auto bounds = detail::group_index_bounds(group_id);
            const auto index_entries = m_storage.m_group_settlement_index.range<std::vector>(
                bounds.first, bounds.second, m_transaction);
            for (const auto& index_entry : index_entries) {
                if (index_entry.first.rfind(bounds.first, 0) != 0) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "group settlement index range contains an invalid key"});
                }
                const auto settlement_id = std::stoull(index_entry.second);
                const auto key_id = std::stoull(index_entry.first.substr(bounds.first.size()));
                if (settlement_id == 0 || settlement_id != key_id) {
                    return fail({StorageResultKind::STORAGE_ERROR,
                                 "group settlement index key/value mismatch"});
                }
                if (settlement_id == excluded_settlement) continue;
                const auto encoded = m_storage.m_settlements.find(
                    std::to_string(settlement_id), m_transaction);
                if (!encoded) return fail({StorageResultKind::STORAGE_ERROR,
                                           "settlement index points to missing fact"});
                const auto record = detail::settlement_record_from_json(
                    nlohmann::json::parse(*encoded));
                if (!record.valid() || record.settlement.execution_group_id != group_id) {
                    return fail({StorageResultKind::STORAGE_ERROR, "invalid indexed settlement record"});
                }
                if (record.settlement.intent_id != roster.intent_id) {
                    return fail({StorageResultKind::CONFLICT, "settlement intent conflicts with roster"});
                }
                records.push_back(record);
            }
            // MDBX orders the derived keys lexicographically, which is not a
            // settlement chronology. Reconciliation observations are replayed
            // before terminal evidence; settlement_id is only a deterministic
            // tie-breaker within the same phase.
            std::stable_sort(records.begin(), records.end(),
                             detail::canonical_settlement_before);
            if (records.empty() && excluded_settlement == 0) {
                return fail({StorageResultKind::INVALID_STATE, "group has no indexed settlements"});
            }

            std::vector<TradeSettlement> normalized;
            std::uint8_t precision = 0;
            bool precision_selected = false;
            for (const auto& record : records) {
                std::optional<MoneyAmount> logical_profit;
                if (record.native_profit.currency == target_currency) {
                    logical_profit = record.native_profit;
                } else if (record.valuation && record.valuation->fresh) {
                    logical_profit = detail::convert_money(
                        record.native_profit, *record.valuation, target_currency);
                } else {
                    std::optional<ValuationResolutionRecord> resolution;
                    if (resolution_override &&
                        resolution_override->settlement_id == record.settlement.settlement_id) {
                        resolution = *resolution_override;
                    } else {
                        const auto encoded_resolution = m_storage.m_valuation_resolutions.find(
                            std::to_string(record.settlement.settlement_id), m_transaction);
                        if (encoded_resolution) {
                            resolution = detail::valuation_resolution_from_json(
                                nlohmann::json::parse(*encoded_resolution));
                        }
                    }
                    if (resolution && resolution->logical_currency == target_currency &&
                        resolution->valuation.fresh && resolution->logical_profit.valid_metadata()) {
                        logical_profit = resolution->logical_profit;
                    }
                }
                if (record.settlement.is_trading_result() && !logical_profit) {
                    return {StorageResultKind::PENDING_VALUATION,
                            "group has a physical settlement without its own valuation"};
                }
                auto event = record.settlement;
                if (logical_profit && record.settlement.is_trading_result()) {
                    if (!precision_selected) {
                        precision = logical_profit->precision;
                        precision_selected = true;
                    }
                    auto rescale = [precision](MoneyAmount value) -> std::optional<MoneyAmount> {
                        if (value.precision == precision) return value;
                        const auto power = detail::power_of_ten(
                            static_cast<std::uint8_t>(value.precision > precision
                                ? value.precision - precision : precision - value.precision));
                        if (power == 0) return std::nullopt;
                        if (value.precision < precision) {
                            const auto magnitude = value.units < 0
                                ? static_cast<std::uint64_t>(-(value.units + 1)) + 1
                                : static_cast<std::uint64_t>(value.units);
                            if (magnitude > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) / power)
                                return std::nullopt;
                            value.units *= static_cast<std::int64_t>(power);
                        } else {
                            if (value.units % static_cast<std::int64_t>(power) != 0) return std::nullopt;
                            value.units /= static_cast<std::int64_t>(power);
                        }
                        value.precision = precision;
                        return value;
                    };
                    logical_profit = rescale(*logical_profit);
                    if (!logical_profit) return fail({StorageResultKind::CONFLICT,
                                                       "group contributions cannot share a fixed-point precision"});
                    event.net_profit = *logical_profit;
                }
                normalized.push_back(event);
            }
            if (!precision_selected) precision = 2;
            std::vector<std::uint64_t> trade_ids;
            trade_ids.reserve(roster.members.size());
            for (const auto& member : roster.members) trade_ids.push_back(member.trade_id);
            aggregate = ExecutionGroupAggregator(
                roster.intent_id, {roster.group_id, roster.expected_members},
                trade_ids, target_currency, precision);
            if (!aggregate.valid()) {
                return fail({StorageResultKind::INVALID_STATE, "execution group roster is not aggregatable"});
            }
            for (const auto& event : normalized) {
                const auto apply_result = aggregate.apply(event);
                if (apply_result != ProgressionResult::APPLIED &&
                    apply_result != ProgressionResult::DUPLICATE) {
                    return fail({StorageResultKind::CONFLICT,
                                 "settlement conflicts with execution group aggregate"});
                }
            }
            if (normalized_receipts) *normalized_receipts = normalized;
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult validate_series_progression(
        const SettlementTransition& transition,
        const ValuationResolutionRecord* resolution_override = nullptr) {
        const auto encoded = m_storage.m_series.find(
            std::to_string(transition.series->series.series_id), m_transaction);
        if (!encoded) return fail({StorageResultKind::NOT_FOUND, "series checkpoint is missing"});
        try {
            const auto before_checkpoint = detail::checkpoint_from_json(
                nlohmann::json::parse(*encoded));
            if (!detail::durable_record_valid(before_checkpoint) ||
                before_checkpoint.series.series_id != transition.series->series.series_id) {
                return fail({StorageResultKind::STORAGE_ERROR, "invalid durable series checkpoint"});
            }
            ExecutionGroupAggregator all_group;
            std::vector<TradeSettlement> all_receipts;
            const auto aggregate_result = build_group_aggregate(
                transition.settlement.settlement.execution_group_id, transition.logical_currency,
                all_group, 0, resolution_override, &all_receipts);
            if (aggregate_result.kind != StorageResultKind::APPLIED) return aggregate_result;
            const auto roster_encoded = m_storage.m_rosters.find(
                std::to_string(transition.settlement.settlement.execution_group_id), m_transaction);
            if (!roster_encoded) return fail({StorageResultKind::INVALID_STATE, "execution roster is missing"});
            const auto roster = detail::roster_from_json(nlohmann::json::parse(*roster_encoded));
            std::uint8_t precision = 2;
            for (const auto& event : all_receipts) {
                if (event.net_profit) { precision = event.net_profit->precision; break; }
            }
            std::vector<std::uint64_t> trade_ids;
            for (const auto& member : roster.members) trade_ids.push_back(member.trade_id);
            ExecutionGroupAggregator before_group(
                roster.intent_id, {roster.group_id, roster.expected_members},
                trade_ids, transition.logical_currency, precision);
            if (!before_group.valid()) {
                return fail({StorageResultKind::INVALID_STATE, "execution group roster is not aggregatable"});
            }
            std::set<SettlementId> already_applied;
            std::map<SettlementId, TradeSettlement> expected_receipts;
            for (const auto& receipt : before_checkpoint.receipts) {
                expected_receipts.emplace(receipt.settlement_id, receipt);
                already_applied.insert(receipt.settlement_id);
            }
            for (const auto& receipt : all_receipts) {
                const auto existing = expected_receipts.find(receipt.settlement_id);
                if (existing != expected_receipts.end() && !(existing->second == receipt)) {
                    return fail({StorageResultKind::CONFLICT,
                                 "series history conflicts with canonical settlement"});
                }
                expected_receipts.emplace(receipt.settlement_id, receipt);
            }
            std::vector<TradeSettlement> receipts_before = before_checkpoint.receipts;
            std::vector<TradeSettlement> receipts_to_apply;
            for (const auto& receipt : all_receipts) {
                if (!already_applied.count(receipt.settlement_id)) receipts_to_apply.push_back(receipt);
            }

            std::map<SettlementId, TradeSettlement> candidate_receipts;
            for (const auto& receipt : transition.series->receipts) {
                if (!candidate_receipts.emplace(receipt.settlement_id, receipt).second) {
                    return fail({StorageResultKind::CONFLICT,
                                 "series checkpoint contains duplicate settlement history"});
                }
            }
            bool complete_history = candidate_receipts.size() == expected_receipts.size();
            for (const auto& expected : expected_receipts) {
                const auto candidate = candidate_receipts.find(expected.first);
                if (candidate == candidate_receipts.end() || !(candidate->second == expected.second)) {
                    complete_history = false;
                    break;
                }
            }
            if (!complete_history) {
                return fail({StorageResultKind::CONFLICT,
                             "series checkpoint does not contain complete settlement history"});
            }

            const std::set<IntentId> candidate_intents(
                transition.series->used_intents.begin(), transition.series->used_intents.end());
            const std::set<std::string> candidate_keys(
                transition.series->used_intent_keys.begin(), transition.series->used_intent_keys.end());
            const std::set<IntentId> expected_intents(
                before_checkpoint.used_intents.begin(), before_checkpoint.used_intents.end());
            const std::set<std::string> expected_keys(
                before_checkpoint.used_intent_keys.begin(), before_checkpoint.used_intent_keys.end());
            if (candidate_intents != expected_intents || candidate_keys != expected_keys ||
                candidate_intents.size() != transition.series->used_intents.size() ||
                candidate_keys.size() != transition.series->used_intent_keys.size()) {
                return fail({StorageResultKind::CONFLICT,
                             "series checkpoint has incomplete idempotency history"});
            }
            if (receipts_to_apply.empty() ||
                before_checkpoint.series.state_revision == (std::numeric_limits<std::uint64_t>::max)() ||
                transition.series->series.state_revision !=
                    before_checkpoint.series.state_revision + 1) {
                return fail({StorageResultKind::REVISION_CONFLICT,
                             "logical completion must advance the series exactly once"});
            }
            SeriesSnapshot before;
            before.series = before_checkpoint.series;
            before.status = before_checkpoint.status;
            before.current_intent_id = before_checkpoint.current_intent_id;
            before.current_group_id = before_checkpoint.current_group_id;
            before.current_step = before_checkpoint.current_step;
            before.outcome = before_checkpoint.current_outcome;
            SeriesSnapshot candidate;
            candidate.series = transition.series->series;
            candidate.status = transition.series->status;
            candidate.current_intent_id = transition.series->current_intent_id;
            candidate.current_group_id = transition.series->current_group_id;
            candidate.current_step = transition.series->current_step;
            candidate.outcome = transition.series->current_outcome;
            std::set<IntentId> used_intents(
                before_checkpoint.used_intents.begin(), before_checkpoint.used_intents.end());
            std::set<std::string> used_keys(
                before_checkpoint.used_intent_keys.begin(), before_checkpoint.used_intent_keys.end());
            const auto progression = SeriesProgression::validate_completion_transition(
                before, candidate, std::move(before_group), receipts_before,
                used_intents, used_keys, receipts_to_apply);
            if (progression == ProgressionResult::APPLIED) return {StorageResultKind::APPLIED, {}};
            if (progression == ProgressionResult::REVISION_CONFLICT ||
                progression == ProgressionResult::REVISION_OVERFLOW) {
                return fail({StorageResultKind::REVISION_CONFLICT,
                             "series progression rejected the durable revision"});
            }
            if (progression == ProgressionResult::SETTLEMENT_CONFLICT ||
                progression == ProgressionResult::WRONG_OPERATION ||
                progression == ProgressionResult::UNKNOWN_MEMBER) {
                return fail({StorageResultKind::CONFLICT,
                             "series progression rejected the settlement identity"});
            }
            return fail({StorageResultKind::INVALID_STATE,
                         "series checkpoint is not the result of the canonical progression"});
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult index_settlement(const TradeSettlement& settlement) {
        if (settlement.execution_group_id == 0 || settlement.settlement_id == 0) {
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid settlement index identity"});
        }
        try {
            const auto key = std::to_string(settlement.execution_group_id) + ":" +
                             std::to_string(settlement.settlement_id);
            const auto value = std::to_string(settlement.settlement_id);
            const auto existing = m_storage.m_group_settlement_index.find(key, m_transaction);
            if (existing) {
                return *existing == value ? StorageResult{StorageResultKind::DUPLICATE, {}}
                                           : fail({StorageResultKind::CONFLICT,
                                                   "settlement group index conflict"});
            }
            m_storage.m_group_settlement_index.insert(key, value, m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_group_reservations(const SettlementTransition& transition) {
        if (!transition.group_reservation_bindings.empty()) {
            for (const auto& binding : transition.group_reservation_bindings) {
                if (binding.reservation.reservation_id == transition.reservation->reservation_id) continue;
                const auto result = put_reservation(binding.reservation, binding.expected_revision);
                if (result.kind != StorageResultKind::APPLIED &&
                    result.kind != StorageResultKind::DUPLICATE) return result;
            }
            return {StorageResultKind::APPLIED, {}};
        }
        if (transition.group_reservations.size() !=
            transition.expected_group_reservation_revisions.size()) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "group reservation revision list is incomplete"});
        }
        for (std::size_t index = 0; index < transition.group_reservations.size(); ++index) {
            const auto result = put_reservation(
                transition.group_reservations[index],
                transition.expected_group_reservation_revisions[index]);
            if (result.kind != StorageResultKind::APPLIED &&
                result.kind != StorageResultKind::DUPLICATE) return result;
        }
        return {StorageResultKind::APPLIED, {}};
    }

    StorageReadResult<SettlementRecord> terminal_settlement_for_member(
        std::uint64_t trade_id, ExecutionGroupId group_id) {
        try {
            const auto bounds = detail::group_index_bounds(group_id);
            const auto index_entries = m_storage.m_group_settlement_index.range<std::vector>(
                bounds.first, bounds.second, m_transaction);
            std::vector<SettlementRecord> candidates;
            for (const auto& entry : index_entries) {
                ++m_terminal_index_visits;
                if (entry.first.rfind(bounds.first, 0) != 0) {
                    return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                            "group settlement index range contains an invalid key"};
                }
                const auto indexed_id = std::stoull(entry.second);
                const auto key_id = std::stoull(entry.first.substr(bounds.first.size()));
                if (indexed_id == 0 || indexed_id != key_id) {
                    return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                            "group settlement index key/value mismatch"};
                }
                const auto encoded = m_storage.m_settlements.find(entry.second, m_transaction);
                if (!encoded) {
                    return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                            "group settlement index points to missing fact"};
                }
                const auto record = detail::settlement_record_from_json(
                    nlohmann::json::parse(*encoded));
                if (!record.valid() || record.settlement.execution_group_id != group_id) {
                    return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                            "group settlement index points to another group"};
                }
                if (record.settlement.trade_id == trade_id) candidates.push_back(record);
            }
            std::stable_sort(candidates.begin(), candidates.end(),
                             detail::canonical_settlement_before);
            std::optional<SettlementRecord> terminal;
            for (const auto& candidate : candidates) {
                if (!candidate.settlement.terminal()) continue;
                if (!terminal) {
                    terminal = candidate;
                } else if (!same_terminal_evidence(terminal->settlement, candidate.settlement)) {
                    return {StorageResultKind::CONFLICT, std::nullopt,
                            "conflicting terminal settlement evidence"};
                }
            }
            if (!terminal) return {StorageResultKind::NOT_FOUND, std::nullopt, {}};
            return {StorageResultKind::APPLIED, std::move(terminal), {}};
        } catch (...) {
            return {StorageResultKind::STORAGE_ERROR, std::nullopt,
                    "failed to read group settlement index"};
        }
    }

    StorageReadResult<RiskReservationState> terminal_reservation_state(
        std::uint64_t trade_id, ExecutionGroupId group_id) {
        const auto terminal = terminal_settlement_for_member(trade_id, group_id);
        if (!terminal.found()) return {terminal.kind, std::nullopt, terminal.message};
        return {StorageResultKind::APPLIED,
                terminal.value->settlement.kind == OutcomeKind::REJECTED ||
                        terminal.value->settlement.kind == OutcomeKind::CANCELLED
                    ? RiskReservationState::RELEASED : RiskReservationState::SETTLED, {}};
    }

    StorageResult validate_terminal_bindings(const SettlementTransition& transition) {
        const auto physical = validate_physical_bindings(transition);
        if (physical.kind != StorageResultKind::APPLIED) return physical;
        const auto roster_encoded = m_storage.m_rosters.find(
            std::to_string(transition.settlement.settlement.execution_group_id), m_transaction);
        if (!roster_encoded) return fail({StorageResultKind::INVALID_STATE, "execution roster is missing"});
        try {
            const auto roster = detail::roster_from_json(nlohmann::json::parse(*roster_encoded));
            if (!roster.valid()) {
                return fail({StorageResultKind::STORAGE_ERROR, "invalid execution roster bindings"});
            }
            const auto member = std::find_if(
                roster.members.begin(), roster.members.end(),
                [&transition](const RosterMemberRecord& value) {
                    return value.trade_id == transition.settlement.settlement.trade_id;
                });
            if (member == roster.members.end()) {
                return fail({StorageResultKind::CONFLICT, "settlement member is absent from roster"});
            }

            struct Binding {
                std::uint64_t trade_id = 0;
                ReservationRecord reservation;
            };
            std::vector<Binding> bindings;
            bindings.push_back({transition.settlement.settlement.trade_id, *transition.reservation});
            if (!transition.group_reservation_bindings.empty()) {
                for (const auto& value : transition.group_reservation_bindings) {
                    bindings.push_back({value.trade_id, value.reservation});
                }
            } else {
                for (const auto& value : transition.group_reservations) {
                    const auto binding = std::find_if(
                        roster.reservation_bindings.begin(), roster.reservation_bindings.end(),
                        [&value](const RosterReservationBinding& expected) {
                            return expected.reservation_id == value.reservation_id;
                        });
                    if (binding == roster.reservation_bindings.end()) {
                        return fail({StorageResultKind::CONFLICT,
                                     "reservation is not bound by the immutable roster"});
                    }
                    bindings.push_back({binding->trade_id, value});
                }
            }

            std::set<std::uint64_t> bound_trades;
            std::set<std::uint64_t> reservation_ids;
            for (const auto& binding : bindings) {
                const auto roster_member = std::find_if(
                    roster.members.begin(), roster.members.end(),
                    [&binding](const RosterMemberRecord& value) {
                        return value.trade_id == binding.trade_id;
                    });
                if (roster_member == roster.members.end() ||
                    !bound_trades.insert(binding.trade_id).second ||
                    !binding.reservation.valid() ||
                    !reservation_ids.insert(binding.reservation.reservation_id).second ||
                    binding.reservation.intent_id != roster.intent_id ||
                    binding.reservation.risk_scope_id != roster_member->risk_scope_id ||
                    binding.reservation.execution_group.group_id != roster.group_id) {
                    return fail({StorageResultKind::CONFLICT,
                                 "reservation binding does not identify one roster member"});
                }

                const auto expected_binding = std::find_if(
                    roster.reservation_bindings.begin(), roster.reservation_bindings.end(),
                    [&binding](const RosterReservationBinding& value) {
                        return value.trade_id == binding.trade_id;
                    });
                if (expected_binding == roster.reservation_bindings.end() ||
                    expected_binding->reservation_id != binding.reservation.reservation_id ||
                    expected_binding->risk_scope_id != binding.reservation.risk_scope_id ||
                    expected_binding->stake.units != binding.reservation.stake.units ||
                    expected_binding->stake.precision != binding.reservation.stake.precision ||
                    expected_binding->stake.currency != binding.reservation.stake.currency ||
                    expected_binding->potential_risk.units != binding.reservation.potential_risk.units ||
                    expected_binding->potential_risk.precision != binding.reservation.potential_risk.precision ||
                    expected_binding->potential_risk.currency != binding.reservation.potential_risk.currency ||
                    expected_binding->idempotency_key != binding.reservation.idempotency_key) {
                    return fail({StorageResultKind::CONFLICT,
                                 "reservation binding conflicts with immutable roster ownership"});
                }

                const auto expected_state = terminal_reservation_state(
                    roster_member->trade_id, roster.group_id);
                if (expected_state.kind == StorageResultKind::STORAGE_ERROR) {
                    return fail({StorageResultKind::STORAGE_ERROR, expected_state.message});
                }
                if (!expected_state.value || binding.reservation.state != *expected_state.value) {
                    return fail({StorageResultKind::INVALID_STATE,
                                 "reservation state does not match its physical settlement"});
                }
            }
            if (bound_trades.size() != roster.members.size()) {
                return fail({StorageResultKind::INVALID_STATE,
                             "logical completion has not bound every physical member"});
            }
            if (transition.series->current_group_id != 0 &&
                transition.series->current_group_id != roster.group_id) {
                return fail({StorageResultKind::CONFLICT, "series group conflicts with roster"});
            }
            if (transition.money_management->last_settlement_id !=
                transition.settlement.settlement.settlement_id) {
                return fail({StorageResultKind::CONFLICT, "money-management settlement binding is invalid"});
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    template<class Table>
    StorageResult put_immutable(Table& table, const std::string& key, const std::string& encoded) {
        try {
            const auto existing = table.find(key, m_transaction);
            if (existing) {
                return *existing == encoded ? StorageResult{StorageResultKind::DUPLICATE, {}}
                                            : fail({StorageResultKind::CONFLICT, "immutable record conflict"});
            }
            table.insert(key, encoded, m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    template<class Table>
    StorageResult put_revisioned(Table& table, const std::string& key, const std::string& encoded,
                                 std::uint64_t new_revision, std::uint64_t expected_revision,
                                 const char* revision_field = "state_revision") {
        try {
            const auto existing = table.find(key, m_transaction);
            if (existing) {
                nlohmann::json current = nlohmann::json::parse(*existing);
                const auto current_revision = current.value(revision_field, std::uint64_t{0});
                if (current_revision == new_revision && *existing == encoded) {
                    return {StorageResultKind::DUPLICATE, {}};
                }
                if (current_revision != expected_revision) {
                    return fail({StorageResultKind::REVISION_CONFLICT, "stale durable revision"});
                }
                if (expected_revision == (std::numeric_limits<std::uint64_t>::max)() ||
                    new_revision != expected_revision + 1) {
                    return fail({StorageResultKind::INVALID_ARGUMENT, "revision must advance by one"});
                }
            } else if (expected_revision != 0 || new_revision != 0) {
                return fail({StorageResultKind::REVISION_CONFLICT, "missing durable record"});
            }
            table.insert_or_assign(key, encoded, m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    static bool active_reservation_state(RiskReservationState state) noexcept {
        return state == RiskReservationState::RESERVED ||
               state == RiskReservationState::SUBMITTED ||
               state == RiskReservationState::EXECUTION_UNKNOWN;
    }

    static bool blocking_operation_state(const std::string& state) noexcept {
        return state == "PREPARED" || state == "SUBMISSION_STARTED" ||
               state == "BROKER_ACCEPTED" || state == "BROKER_ID_PERSISTED" ||
               state == "EXECUTED" || state == "EXECUTION_UNKNOWN" ||
               state == "RECONCILIATION_REQUIRED";
    }

    StorageResult ensure_admission_scope_index_ready() {
        if (!m_storage.m_admission_scope_index_verified &&
            !m_rebuilt_admission_scope_index) {
            return fail({StorageResultKind::INVALID_STATE,
                         "admission scope index failed startup audit; rebuild required"});
        }
        try {
            const auto marker = m_storage.m_admission_scope_index.find(
                detail::admission_scope_index_marker, m_transaction);
            if (marker) {
                const auto document = nlohmann::json::parse(*marker);
                if (document.value("schema_version", std::uint32_t{0}) !=
                    trading_storage_schema_version ||
                    document.value("scope_identity_version", std::uint32_t{0}) !=
                    detail::admission_scope_identity_version) {
                    return fail({StorageResultKind::UNSUPPORTED_SCHEMA,
                                 "unsupported admission scope index schema"});
                }
                return {StorageResultKind::APPLIED, {}};
            }

            // A missing projection is safe only for a genuinely new empty
            // database. Existing data requires the explicit maintenance pass.
            if (!m_storage.m_journal.empty(m_transaction) ||
                !m_storage.m_rosters.empty(m_transaction) ||
                !m_storage.m_reservations.empty(m_transaction) ||
                !m_storage.m_risk_scope_gates.empty(m_transaction)) {
                return fail({StorageResultKind::INVALID_STATE,
                             "admission scope index requires explicit rebuild"});
            }
            m_storage.m_admission_scope_index.insert_or_assign(
                detail::admission_scope_index_marker,
                detail::admission_scope_index_schema().dump(),
                m_transaction);
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    StorageResult put_scope_index_entry(
        std::uint64_t risk_scope_id, const char* category,
        const std::string& identity, const nlohmann::json& projection) {
        if (risk_scope_id == 0 || identity.empty()) {
            return fail({StorageResultKind::INVALID_ARGUMENT,
                         "invalid admission scope index identity"});
        }
        const auto key = detail::admission_scope_index_key(
            risk_scope_id, category, identity);
        const auto encoded = projection.dump();
        const auto existing = m_storage.m_admission_scope_index.find(key, m_transaction);
        if (existing) {
            return *existing == encoded
                ? StorageResult{StorageResultKind::APPLIED, {}}
                : fail({StorageResultKind::CONFLICT,
                        "admission scope index payload conflicts"});
        }
        m_storage.m_admission_scope_index.insert(key, encoded, m_transaction);
        return {StorageResultKind::APPLIED, {}};
    }

    void erase_scope_index_entry(
        std::uint64_t risk_scope_id, const char* category,
        const std::string& identity) {
        if (risk_scope_id != 0 && !identity.empty()) {
            m_storage.m_admission_scope_index.erase(
                detail::admission_scope_index_key(risk_scope_id, category, identity),
                m_transaction);
        }
    }

    StorageResult sync_reservation_scope_index(
        const std::optional<ReservationRecord>& previous,
        const ReservationRecord& current) {
        const auto identity = bind_risk_scope_identity(current);
        if (identity.kind != StorageResultKind::APPLIED) return identity;
        if (previous && active_reservation_state(previous->state)) {
            erase_scope_index_entry(previous->risk_scope_id, "reservation",
                                    std::to_string(previous->reservation_id));
        }
        if (!active_reservation_state(current.state)) {
            return {StorageResultKind::APPLIED, {}};
        }
        return put_scope_index_entry(
            current.risk_scope_id, "reservation",
            std::to_string(current.reservation_id),
            nlohmann::json{{"schema_version", trading_storage_schema_version},
                           {"kind", "RESERVATION"},
                           {"group_id", current.execution_group.group_id},
                           {"reservation_id", current.reservation_id}});
    }

    StorageResult sync_operation_scope_index(const JournalEvent& event) {
        const auto risk_scope_id = event.payload.value(
            "risk_scope_id", std::uint64_t{0});
        const auto group_id = event.payload.value("group_id", ExecutionGroupId{0});
        const auto operation_id = event.payload.value("operation_id", std::string{});
        if (risk_scope_id == 0 || group_id == 0 || operation_id.empty()) {
            return fail({StorageResultKind::STORAGE_ERROR,
                         "execution operation has invalid admission index identity"});
        }
        const auto state = event.payload.value("state", std::string{});
        if (!blocking_operation_state(state) && state != "SETTLED" &&
            state != "REJECTED" && state != "CANCELLED") {
            return fail({StorageResultKind::STORAGE_ERROR,
                         "execution operation has invalid admission index state"});
        }
        erase_scope_index_entry(risk_scope_id, "operation", operation_id);
        if (!blocking_operation_state(state)) {
            return {StorageResultKind::APPLIED, {}};
        }
        return put_scope_index_entry(
            risk_scope_id, "operation", operation_id,
            nlohmann::json{{"schema_version", trading_storage_schema_version},
                           {"kind", "OPERATION"},
                           {"group_id", group_id},
                           {"operation_id", operation_id},
                           {"state", state}});
    }

    StorageResult index_scope_gate(const RiskScopeGateRecord& gate) {
        const auto first_scope = (std::min)(gate.risk_scope_id, gate.related_scope_id);
        const auto second_scope = (std::max)(gate.risk_scope_id, gate.related_scope_id);
        const auto projection = nlohmann::json{
            {"schema_version", trading_storage_schema_version},
            {"kind", "GATE"},
            {"group_id", ExecutionGroupId{0}},
            {"scope_a", first_scope},
            {"scope_b", second_scope},
            {"conflict_id", gate.conflict_id}};
        auto result = put_scope_index_entry(
            gate.risk_scope_id, "gate", gate.conflict_id, projection);
        if (result.kind != StorageResultKind::APPLIED) return result;
        return put_scope_index_entry(
            gate.related_scope_id, "gate", gate.conflict_id, projection);
    }

    StorageResult clear_group_scope_index(const JournalEvent& event) {
        try {
            if (event.aggregate_id.rfind("group:", 0) != 0) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "group completion identity is malformed"});
            }
            std::size_t length = 0;
            const auto group_id = std::stoull(event.aggregate_id.substr(6), &length);
            if (length != event.aggregate_id.size() - 6 || group_id == 0) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "group completion identity is malformed"});
            }
            const auto encoded_roster = m_storage.m_rosters.find(
                std::to_string(group_id), m_transaction);
            if (!encoded_roster) {
                return fail({StorageResultKind::INVALID_STATE,
                             "group completion roster is missing"});
            }
            const auto roster = detail::roster_from_json(
                nlohmann::json::parse(*encoded_roster));
            if (!roster.valid()) {
                return fail({StorageResultKind::STORAGE_ERROR,
                             "group completion roster is invalid"});
            }
            // Rebuilds encounter journal data supplied outside this API too.
            // A completion label alone is never authority to release risk.
            const auto declared = detail::group_outcome_from_json(event.payload);
            const auto currency = declared.net_profit
                ? declared.net_profit->currency : roster.members.front().stake.currency;
            ExecutionGroupAggregator aggregate;
            const auto aggregated = build_group_aggregate(group_id, currency, aggregate);
            if (aggregated.kind != StorageResultKind::APPLIED) return fail(aggregated);
            const auto outcome = aggregate.outcome();
            if (!outcome.final || !outcome.all_members_terminal ||
                outcome.aggregation_status != AggregationStatus::READY ||
                !detail::same_group_outcome(outcome, declared)) {
                return fail({StorageResultKind::INVALID_STATE,
                             "group completion is not supported by terminal physical facts"});
            }
            for (const auto& binding : roster.reservation_bindings) {
                const auto encoded = m_storage.m_reservations.find(
                    std::to_string(binding.reservation_id), m_transaction);
                if (!encoded) return fail({StorageResultKind::INVALID_STATE,
                                           "completed group reservation is missing"});
                const auto reservation = detail::reservation_from_json(
                    nlohmann::json::parse(*encoded));
                if (!reservation.valid() ||
                    !detail::reservation_matches_binding(reservation, binding, roster) ||
                    active_reservation_state(reservation.state)) {
                    return fail({StorageResultKind::INVALID_STATE,
                                 "completed group still has unresolved reservation risk"});
                }
            }
            std::set<std::uint64_t> scopes;
            for (const auto& member : roster.members) scopes.insert(member.risk_scope_id);
            for (const auto risk_scope_id : scopes) {
                const auto bounds = detail::admission_scope_index_bounds(risk_scope_id);
                const auto entries = m_storage.m_admission_scope_index.range<std::vector>(
                    bounds.first, bounds.second, m_transaction);
                for (const auto& entry : entries) {
                    ++m_admission_scope_index_visits;
                    if (entry.first.rfind(bounds.first, 0) != 0) {
                        return fail({StorageResultKind::STORAGE_ERROR,
                                     "admission scope index contains an invalid key"});
                    }
                    const auto projection = nlohmann::json::parse(entry.second);
                    if (projection.value("kind", std::string{}) == "OPERATION" &&
                        projection.value("group_id", ExecutionGroupId{0}) == group_id) {
                        m_storage.m_admission_scope_index.erase(entry.first, m_transaction);
                    }
                }
            }
            return {StorageResultKind::APPLIED, {}};
        } catch (const std::exception& error) {
            return fail({StorageResultKind::STORAGE_ERROR, error.what()});
        }
    }

    static bool valid_schema(std::uint32_t value) noexcept {
        return value == trading_storage_schema_version;
    }

    StorageResult fail(StorageResult result) {
        m_failed = true;
        return result;
    }

    SequenceResult fail_sequence(const std::string& message) {
        m_failed = true;
        return {StorageResultKind::INVALID_ARGUMENT, 0, message};
    }

    TradingSystemStorage& m_storage;
    friend class detail::RecoveryDiscoveryIndex;
    StorageResult sync_recovery_journal(const JournalEvent& event);
    StorageResult sync_recovery_settlement(const SettlementRecord& settlement);
    StorageResult sync_recovery_valuation(SettlementId id);
    StorageResult seal_recovery_manifest();
    std::uint64_t m_published_recovery_generation = 0;
    bool m_recovery_index_checked = false;
    StorageResult append_notification(const JournalEvent& event, const std::string& type,
                                     const nlohmann::json& payload);
    std::unique_lock<std::mutex> m_write_lock;
    mdbxc::Transaction m_transaction;
    bool m_failed = false;
    bool m_closed = false;
    std::set<ExecutionGroupId> m_touched_rosters;
    std::set<std::uint64_t> m_touched_reservations;
    std::size_t m_roster_validation_checks = 0;
    std::size_t m_admission_scope_index_visits = 0;
    std::size_t m_journal_point_reads = 0;
    std::size_t m_terminal_index_visits = 0;
    bool m_rebuilt_admission_scope_index = false;
    std::size_t m_risk_scope_identity_checks = 0;
    std::size_t m_reservation_history_visits = 0;
};

inline TradingSystemStorage::UnitOfWork TradingSystemStorage::begin() {
    return UnitOfWork(*this);
}

inline StorageResult TradingSystemStorage::audit_admission_scope_index() {
    auto unit = begin();
    return unit.audit_admission_scope_index();
}

} // namespace optionx::trading_system

#include "detail/DurableNotification.ipp"

#endif // OPTIONX_HEADER_TRADING_SYSTEM_STORAGE_HPP_INCLUDED
