#pragma once
#ifndef OPTIONX_HEADER_TRADING_SYSTEM_DETAIL_RECOVERY_DISCOVERY_HPP_INCLUDED
#define OPTIONX_HEADER_TRADING_SYSTEM_DETAIL_RECOVERY_DISCOVERY_HPP_INCLUDED

/// \file RecoveryDiscovery.hpp
/// \brief Audited shadow discovery; canonical recovery remains authoritative.

namespace optionx::trading_system {

enum class RecoveryDiscoveryKind { OUTSTANDING_OPERATIONS, INCOMPLETE_GROUPS, PENDING_VALUATIONS };

struct RecoveryDiscoveryCursor {
    std::uint64_t generation = 0;
    std::uint64_t index_revision = 0;
    std::string journal_watermark;
    std::string last_key;
};

struct RecoveryDiscoveryQuery {
    std::uint64_t risk_scope_id = 0;
    std::uint64_t account_id = 0;
    RecoveryDiscoveryKind kind = RecoveryDiscoveryKind::OUTSTANDING_OPERATIONS;
    std::optional<RecoveryDiscoveryCursor> cursor;
    std::size_t max_items = 64;
    std::size_t max_bytes = 1024 * 1024;
};

struct RecoveryDiscoveryEntry {
    std::optional<ExecutionOperationRecord> operation;
    std::optional<SettlementRecord> pending_valuation;
};

struct RecoveryDiscoveryPage {
    StorageResultKind kind = StorageResultKind::STORAGE_ERROR;
    std::string message;
    std::vector<RecoveryDiscoveryEntry> entries;
    std::optional<RecoveryDiscoveryCursor> next;
    std::size_t index_visits = 0;
    std::size_t index_point_reads = 0;
    std::size_t canonical_reads = 0;
    std::size_t metadata_reads = 0;
    std::size_t payload_bytes_read = 0;
    bool succeeded() const noexcept { return kind == StorageResultKind::APPLIED; }
};

namespace detail {

/// \class RecoveryDiscoveryIndex
/// \brief One derived table, using the existing storage connection and writer UOW.
class RecoveryDiscoveryIndex {
    using Json = nlohmann::json;
    using Rows = std::map<std::string, std::string>;
    const TradingSystemStorage& s;
    const mdbxc::Transaction& txn;
    std::uint64_t publishing_generation;
    bool* writer_checked;
    RecoveryDiscoveryPage* statistics = nullptr;

    template<class Table>
    std::optional<std::string> find(const Table& table, const std::string& key,
                                  std::size_t RecoveryDiscoveryPage::*counter) const {
        auto value = table.find(key, txn);
        if (statistics) {
            ++(statistics->*counter);
            if (value) statistics->payload_bytes_read += value->size();
        }
        return value;
    }

    static void require(bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    }
    static std::string number(std::uint64_t id) {
        auto value = std::to_string(id);
        return std::string(20 - value.size(), '0') + value;
    }
    static std::string owner(std::uint64_t scope, std::uint64_t account) {
        return number(scope) + "|" + number(account) + "|";
    }
    static std::string group_prefix(std::uint64_t group) { return "b|" + number(group) + "|"; }
    static bool terminal(ExecutionOperationState state) {
        return state == ExecutionOperationState::SETTLED || state == ExecutionOperationState::REJECTED ||
               state == ExecutionOperationState::CANCELLED;
    }
    static ExecutionOperationRecord operation(const JournalEvent& event) {
        require(!event.payload.contains("platform_receipt_version") ||
            (event.payload.at("platform_receipt_version").is_number_integer() &&
             event.payload.at("platform_receipt_version") == 1), "unsupported platform operation extension");
        const auto value = event.payload.get<ExecutionOperationRecord>();
        require(value.valid() && value.operation_id.size() <= 128 &&
                value.client_operation_id.size() <= 256, "invalid recovery operation identity");
        for (const auto* field : {"intent_id", "group_id", "trade_id", "account_id", "risk_scope_id", "state_revision"}) {
            const auto& number_value = event.payload.at(field);
            require(number_value.is_number_integer() &&
                (number_value.is_number_unsigned() || number_value.get<std::int64_t>() >= 0),
                "negative or nonintegral recovery identity");
        }
        require(event.aggregate_id == "operation:" + value.operation_id &&
                event.state_revision == value.state_revision &&
                event.idempotency_key == ExecutionRecoveryManager::operation_key(value),
                "recovery operation event binding conflict");
        return value;
    }
    static std::string reference(const JournalEvent& event) {
        const auto value = operation(event);
        require(journal_to_json(event).dump().size() <= 16384, "recovery operation exceeds fact byte limit");
        return Json{{"version", 1}, {"key", event.idempotency_key}, {"event_id", event.event_id},
            {"revision", event.state_revision}, {"operation_id", value.operation_id},
            {"group_id", value.group_id}, {"trade_id", value.trade_id},
            {"account_id", value.account_id}, {"risk_scope_id", value.risk_scope_id}}.dump();
    }
    std::string watermark() const {
        return find(s.m_sequences, "journal_event", &RecoveryDiscoveryPage::metadata_reads).value_or("1");
    }

    Json manifest() const {
        const auto bytes = find(s.m_recovery_index, "!manifest", &RecoveryDiscoveryPage::index_point_reads);
        if (!bytes) return nullptr;
        const auto value = Json::parse(*bytes);
        require(value.at("schema") == "optionx.ts.recovery-index/v1" && value.at("version") == 1,
                "unsupported recovery index manifest");
        require(value.at("generation").is_number_unsigned() && value.at("generation").get<std::uint64_t>() != 0,
                "invalid recovery generation");
        require(value.at("revision").is_number_unsigned(), "invalid recovery index revision");
        return value;
    }
    bool enabled(std::uint64_t publishing = 0) const {
        const auto value = manifest();
        if (value.is_null()) {
            require(s.m_recovery_index.empty(txn), "recovery index has no manifest");
            return false;
        }
        const auto expected_generation = publishing ? publishing : publishing_generation;
        require(value.at("generation") == (expected_generation ? expected_generation : s.m_verified_recovery_generation),
                "recovery generation requires audit");
        if (writer_checked && !*writer_checked) {
            require(value.at("entries") == s.m_recovery_index.count(txn) - 1,
                    "recovery index entry count changed outside its UOW");
            *writer_checked = true;
        }
        return true;
    }
    JournalEvent resolve(const std::string& bytes) const {
        const auto ref = Json::parse(bytes);
        require(ref.at("version") == 1, "unsupported recovery reference");
        const auto stored = find(s.m_journal, ref.at("key").get<std::string>(), &RecoveryDiscoveryPage::canonical_reads);
        require(stored.has_value(), "recovery reference has no canonical fact");
        require(stored->size() <= 16384, "recovery operation exceeds fact byte limit");
        const auto event = journal_from_json(Json::parse(*stored));
        require(event.schema_version == trading_storage_schema_version &&
                event.event_type == "EXECUTION_OPERATION" && reference(event) == bytes,
                "recovery reference differs from canonical fact");
        return event;
    }
    static void put_operation(Rows& rows, const JournalEvent& event, bool completed) {
        const auto op = operation(event);
        const auto ref = reference(event);
        const auto suffix = owner(op.risk_scope_id, op.account_id) + op.operation_id;
        rows["h|" + op.operation_id] = ref;
        if (!terminal(op.state)) rows["o|" + suffix] = ref;
        if (!completed) {
            rows[group_prefix(op.group_id) + op.operation_id] = ref;
            rows["p|" + owner(op.risk_scope_id, op.account_id) + number(op.group_id) + "|" + op.operation_id] = ref;
        }
    }
    void erase_operation(const ExecutionOperationRecord& op, bool erase_outstanding = true) {
        if (erase_outstanding)
            s.m_recovery_index.erase("o|" + owner(op.risk_scope_id, op.account_id) + op.operation_id, txn);
        s.m_recovery_index.erase(group_prefix(op.group_id) + op.operation_id, txn);
        s.m_recovery_index.erase("p|" + owner(op.risk_scope_id, op.account_id) + number(op.group_id) + "|" + op.operation_id, txn);
    }
    std::pair<std::string, std::string> valuation(const SettlementRecord& record) const {
        const auto encoded = find(s.m_physical_trades, std::to_string(record.settlement.trade_id), &RecoveryDiscoveryPage::canonical_reads);
        require(encoded.has_value(), "pending valuation has no physical identity");
        require(encoded->size() <= 16384, "pending valuation physical identity exceeds byte limit");
        const auto physical = physical_trade_from_json(Json::parse(*encoded));
        require(physical.valid() && physical.intent_id == record.settlement.intent_id &&
            physical.group_id == record.settlement.execution_group_id && physical.account_id != 0 && physical.risk_scope_id != 0,
            "pending valuation physical binding conflict");
        const auto bytes = Json{{"version", 1}, {"account_id", physical.account_id}, {"risk_scope_id", physical.risk_scope_id},
                 {"record", settlement_record_to_json(record)}}.dump();
        require(bytes.size() <= 16384, "pending valuation exceeds byte limit");
        return {"v|" + owner(physical.risk_scope_id, physical.account_id) + number(record.settlement.settlement_id), bytes};
    }

    Rows expected() const {
        std::vector<std::pair<std::string, std::string>> journals;
        s.m_journal.load(journals, txn);
        StorageCollectionResult<JournalEvent> operations{StorageResultKind::APPLIED, {}, {}};
        std::map<std::string, JournalEvent> heads;
        Rows result;
        for (const auto& pair : journals) {
            const auto event = journal_from_json(Json::parse(pair.second));
            require(event.schema_version == trading_storage_schema_version && event.idempotency_key == pair.first,
                    "invalid canonical journal schema/key");
            if (event.event_type == "EXECUTION_OPERATION") {
                const auto op = operation(event);
                operations.values.push_back(event);
                auto found = heads.find(op.operation_id);
                if (found == heads.end() || found->second.state_revision < event.state_revision)
                    heads[op.operation_id] = event;
            } else if (event.event_type == "GROUP_COMPLETION") {
                require(event.aggregate_id.rfind("group:", 0) == 0, "invalid completion identity");
                const auto group = event.aggregate_id.substr(6);
                const auto id = std::stoull(group);
                require(id != 0 && std::to_string(id) == group, "invalid completion group");
                require(result.emplace("c|" + number(id), pair.second).second, "duplicate group completion");
            }
        }
        const auto verified = ExecutionRecoveryManager::recover_journal(operations);
        require(verified.succeeded(), verified.diagnostic.c_str());
        for (const auto& head : heads) {
            const auto op = operation(head.second);
            put_operation(result, head.second, result.count("c|" + number(op.group_id)) != 0);
        }
        std::vector<std::pair<std::string, std::string>> settlements;
        s.m_settlements.load(settlements, txn);
        for (const auto& pair : settlements) {
            const auto document = Json::parse(pair.second);
            require(document.at("schema_version") == trading_storage_schema_version, "unsupported settlement schema");
            const auto record = settlement_record_from_json(document);
            require(record.valid() && pair.first == std::to_string(record.settlement.settlement_id), "invalid pending valuation fact");
            if (!record.logical_outcome_ready && !s.m_valuation_resolutions.find(pair.first, txn)) {
                const auto entry = valuation(record);
                result.emplace(entry);
            }
        }
        return result;
    }

public:
    RecoveryDiscoveryIndex(const TradingSystemStorage& storage, const mdbxc::Transaction& transaction,
                           std::uint64_t publishing = 0, bool* checked = nullptr)
        : s(storage), txn(transaction), publishing_generation(publishing), writer_checked(checked) {}

    void seal(std::uint64_t publishing = 0) {
        if (!enabled(publishing)) return;
        auto value = manifest();
        const auto revision = value.at("revision").get<std::uint64_t>();
        require(revision != (std::numeric_limits<std::uint64_t>::max)(), "recovery index revision exhausted");
        value["revision"] = revision + 1;
        value["journal_watermark"] = watermark();
        value["entries"] = s.m_recovery_index.count(txn) - 1;
        s.m_recovery_index.insert_or_assign("!manifest", value.dump(), txn);
    }
    void journal(const JournalEvent& event) {
        if (!enabled()) return;
        if (event.event_type == "EXECUTION_OPERATION") {
            const auto op = operation(event);
            const auto old = s.m_recovery_index.find("h|" + op.operation_id, txn);
            if (old) {
                const auto previous_event = resolve(*old);
                const auto previous = operation(previous_event);
                require(event.event_id > previous_event.event_id &&
                    previous.state_revision != (std::numeric_limits<std::uint64_t>::max)() &&
                    op.state_revision == previous.state_revision + 1 &&
                    ExecutionRecoveryManager::same_identity(previous, op) &&
                    ExecutionRecoveryManager::transition_allowed(previous.state, op.state) &&
                    (previous.broker_trade_id.empty() || previous.broker_trade_id == op.broker_trade_id),
                    "recovery head revision or identity conflict");
                erase_operation(previous);
            } else require(op.state_revision == 0 && op.state == ExecutionOperationState::PREPARED && op.broker_trade_id.empty(),
                           "recovery chain must begin at PREPARED");
            Rows rows;
            put_operation(rows, event, s.m_recovery_index.find("c|" + number(op.group_id), txn).has_value());
            for (const auto& row : rows) s.m_recovery_index.insert_or_assign(row.first, row.second, txn);
        } else if (event.event_type == "GROUP_COMPLETION") {
            const auto group = event.aggregate_id.substr(6);
            const auto id = std::stoull(group);
            require(event.aggregate_id == "group:" + std::to_string(id) && id != 0, "invalid completion group");
            const auto prefix = group_prefix(id);
            const auto members = s.m_recovery_index.range<std::vector>(prefix, prefix + "\xff", txn);
            for (const auto& member : members) erase_operation(operation(resolve(member.second)), false);
            s.m_recovery_index.insert("c|" + number(id), journal_to_json(event).dump(), txn);
        }
    }
    void settlement(const SettlementRecord& value) {
        if (!enabled()) return;
        if (!value.logical_outcome_ready && !s.m_valuation_resolutions.find(std::to_string(value.settlement.settlement_id), txn)) {
            const auto entry = valuation(value);
            s.m_recovery_index.insert_or_assign(entry.first, entry.second, txn);
        }
    }
    void resolved(SettlementId id) {
        if (!enabled()) return;
        const auto bytes = s.m_settlements.find(std::to_string(id), txn);
        require(bytes.has_value(), "valuation resolution lost its settlement");
        const auto entry = valuation(settlement_record_from_json(Json::parse(*bytes)));
        s.m_recovery_index.erase(entry.first, txn);
    }
    std::uint64_t rebuild(std::uint64_t expected_generation) {
        const auto previous = manifest();
        const auto generation = previous.is_null() ? std::uint64_t{0} : previous.at("generation").get<std::uint64_t>();
        require(generation == expected_generation && generation != (std::numeric_limits<std::uint64_t>::max)(),
                "recovery migration generation conflict");
        const auto rows = expected();
        s.m_recovery_index.clear(txn);
        for (const auto& row : rows) s.m_recovery_index.insert(row.first, row.second, txn);
        s.m_recovery_index.insert("!manifest", Json{{"schema", "optionx.ts.recovery-index/v1"},
            {"version", 1}, {"generation", generation + 1}, {"revision", std::uint64_t{0}}, {"entries", rows.size()},
            {"journal_watermark", watermark()}}.dump(), txn);
        return generation + 1;
    }
    std::uint64_t audit() const {
        const auto value = manifest();
        if (value.is_null()) {
            require(s.m_recovery_index.empty(txn), "recovery manifest missing");
            return 0;
        }
        require(value.at("journal_watermark") == watermark(), "recovery journal watermark is stale");
        const auto rows = expected();
        std::vector<std::pair<std::string, std::string>> actual;
        s.m_recovery_index.load(actual, txn);
        Rows compared(actual.begin(), actual.end());
        compared.erase("!manifest");
        require(value.at("entries") == rows.size() && compared == rows, "recovery index differs from canonical facts");
        return value.at("generation").get<std::uint64_t>();
    }

    RecoveryDiscoveryPage page(const RecoveryDiscoveryQuery& query) {
        RecoveryDiscoveryPage result;
        statistics = &result;
        require(s.m_admission_scope_index_verified, "canonical admission startup audit failed");
        require(query.account_id != 0 && query.risk_scope_id != 0 && query.max_items > 0 && query.max_items <= 64 &&
            query.max_bytes > 0 && query.max_bytes <= 1024 * 1024, "invalid recovery page limits or owner");
        require(enabled(), "legacy recovery storage requires explicit migration");
        const auto marker = manifest();
        require(marker.at("journal_watermark") == watermark() &&
            marker.at("entries") == s.m_recovery_index.count(txn) - 1, "recovery manifest does not match storage");
        std::string category;
        switch (query.kind) {
            case RecoveryDiscoveryKind::OUTSTANDING_OPERATIONS: category = "o|"; break;
            case RecoveryDiscoveryKind::INCOMPLETE_GROUPS: category = "p|"; break;
            case RecoveryDiscoveryKind::PENDING_VALUATIONS: category = "v|"; break;
            default: throw std::runtime_error("invalid recovery discovery kind");
        }
        const auto prefix = category + owner(query.risk_scope_id, query.account_id);
        auto start = prefix;
        if (query.cursor) {
            require(query.cursor->generation == marker.at("generation") &&
                query.cursor->index_revision == marker.at("revision") &&
                query.cursor->journal_watermark == marker.at("journal_watermark") &&
                query.cursor->last_key.rfind(prefix, 0) == 0 && query.cursor->last_key.size() <= 512 &&
                find(s.m_recovery_index, query.cursor->last_key, &RecoveryDiscoveryPage::index_point_reads).has_value(), "stale or foreign recovery cursor");
            start = query.cursor->last_key + '\0';
        }
        std::size_t accepted_bytes = 0;
        std::string last;
        s.m_recovery_index.for_each_range(start, prefix + "\xff", [&](const std::string& key, const std::string& bytes) {
            ++result.index_visits;
            result.payload_bytes_read += bytes.size();
            require(key.rfind(prefix, 0) == 0 && bytes.size() <= 16384, "invalid recovery index row");
            if (result.entries.size() == query.max_items) {
                result.next = RecoveryDiscoveryCursor{marker.at("generation").get<std::uint64_t>(),
                    marker.at("revision").get<std::uint64_t>(), marker.at("journal_watermark").get<std::string>(), last};
                return false;
            }
            RecoveryDiscoveryEntry entry;
            std::size_t item_bytes = bytes.size();
            if (query.kind == RecoveryDiscoveryKind::PENDING_VALUATIONS) {
                const auto row = Json::parse(bytes);
                const auto record = settlement_record_from_json(row.at("record"));
                const auto fact = find(s.m_settlements, std::to_string(record.settlement.settlement_id), &RecoveryDiscoveryPage::canonical_reads);
                require(fact.has_value() && Json::parse(*fact) == row.at("record") && record.valid() &&
                    !record.logical_outcome_ready && !find(s.m_valuation_resolutions, std::to_string(record.settlement.settlement_id), &RecoveryDiscoveryPage::canonical_reads),
                    "pending valuation index is stale or conflicting");
                const auto expected_entry = valuation(record);
                require(expected_entry.first == key && expected_entry.second == bytes, "foreign valuation owner");
                item_bytes += fact->size();
                entry.pending_valuation = record;
            } else {
                const auto event = resolve(bytes);
                const auto op = operation(event);
                const auto head = find(s.m_recovery_index, "h|" + op.operation_id, &RecoveryDiscoveryPage::index_point_reads);
                require(head && *head == bytes && op.account_id == query.account_id && op.risk_scope_id == query.risk_scope_id,
                        "foreign or stale recovery head");
                require(key == prefix + (query.kind == RecoveryDiscoveryKind::INCOMPLETE_GROUPS ? number(op.group_id) + "|" : "") + op.operation_id,
                        "recovery entry key differs from canonical identity");
                if (query.kind == RecoveryDiscoveryKind::OUTSTANDING_OPERATIONS)
                    require(!terminal(op.state), "terminal operation in outstanding index");
                else require(!find(s.m_recovery_index, "c|" + number(op.group_id), &RecoveryDiscoveryPage::index_point_reads), "completed group in recovery index");
                item_bytes += journal_to_json(event).dump().size();
                entry.operation = op;
            }
            if (item_bytes > query.max_bytes - accepted_bytes) {
                require(!result.entries.empty(), "recovery page byte budget cannot fit its first item");
                result.next = RecoveryDiscoveryCursor{marker.at("generation").get<std::uint64_t>(),
                    marker.at("revision").get<std::uint64_t>(), marker.at("journal_watermark").get<std::string>(), last};
                return false;
            }
            accepted_bytes += item_bytes;
            result.entries.push_back(std::move(entry));
            last = key;
            return true;
        }, txn);
        result.kind = StorageResultKind::APPLIED;
        return result;
    }
};
} // namespace detail

inline StorageResult TradingSystemStorage::audit_recovery_index() {
    auto unit = begin();
    try {
        m_verified_recovery_generation = detail::RecoveryDiscoveryIndex(*this, unit.m_transaction).audit();
        return {m_verified_recovery_generation ? StorageResultKind::APPLIED : StorageResultKind::NOT_FOUND, {}};
    } catch (const std::exception& e) {
        m_verified_recovery_generation = 0;
        return {StorageResultKind::INVALID_STATE, e.what()};
    }
}
inline StorageResult TradingSystemStorage::UnitOfWork::rebuild_recovery_index(std::uint64_t generation) {
    try {
        m_published_recovery_generation = detail::RecoveryDiscoveryIndex(m_storage, m_transaction).rebuild(generation);
        return {StorageResultKind::APPLIED, {}};
    } catch (const std::exception& e) { return fail({StorageResultKind::INVALID_STATE, e.what()}); }
}
inline StorageResult TradingSystemStorage::UnitOfWork::sync_recovery_journal(const JournalEvent& event) {
    try { detail::RecoveryDiscoveryIndex(m_storage, m_transaction, m_published_recovery_generation, &m_recovery_index_checked).journal(event); return {StorageResultKind::APPLIED, {}}; }
    catch (const std::exception& e) { return fail({StorageResultKind::INVALID_STATE, e.what()}); }
}
inline StorageResult TradingSystemStorage::UnitOfWork::sync_recovery_settlement(const SettlementRecord& value) {
    try { detail::RecoveryDiscoveryIndex(m_storage, m_transaction, m_published_recovery_generation, &m_recovery_index_checked).settlement(value); return {StorageResultKind::APPLIED, {}}; }
    catch (const std::exception& e) { return fail({StorageResultKind::INVALID_STATE, e.what()}); }
}
inline StorageResult TradingSystemStorage::UnitOfWork::sync_recovery_valuation(SettlementId id) {
    try { detail::RecoveryDiscoveryIndex(m_storage, m_transaction, m_published_recovery_generation, &m_recovery_index_checked).resolved(id); return {StorageResultKind::APPLIED, {}}; }
    catch (const std::exception& e) { return fail({StorageResultKind::INVALID_STATE, e.what()}); }
}
inline StorageResult TradingSystemStorage::UnitOfWork::seal_recovery_manifest() {
    try { detail::RecoveryDiscoveryIndex(m_storage, m_transaction, m_published_recovery_generation, &m_recovery_index_checked).seal(); return {StorageResultKind::APPLIED, {}}; }
    catch (const std::exception& e) { return fail({StorageResultKind::INVALID_STATE, e.what()}); }
}
inline RecoveryDiscoveryPage TradingSystemStorage::recovery_discovery(const RecoveryDiscoveryQuery& query) const {
    std::lock_guard<std::mutex> lock(m_write_mutex);
    try {
        auto transaction = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        return detail::RecoveryDiscoveryIndex(*this, transaction).page(query);
    } catch (const std::exception& e) {
        RecoveryDiscoveryPage result;
        result.kind = StorageResultKind::INVALID_STATE;
        result.message = e.what();
        return result;
    }
}
} // namespace optionx::trading_system
#endif // OPTIONX_HEADER_TRADING_SYSTEM_DETAIL_RECOVERY_DISCOVERY_HPP_INCLUDED
