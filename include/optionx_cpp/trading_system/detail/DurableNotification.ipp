#pragma once
#ifndef OPTIONX_HEADER_TRADING_SYSTEM_DETAIL_DURABLE_NOTIFICATION_IPP_INCLUDED
#define OPTIONX_HEADER_TRADING_SYSTEM_DETAIL_DURABLE_NOTIFICATION_IPP_INCLUDED
/// \file DurableNotification.ipp
/// \brief Transaction-aware outbox operations; included by TradingSystemStorage.

namespace optionx::trading_system {
namespace detail::notifications {
inline nlohmann::json configuration(const std::optional<std::string>& bytes) {
    if (!bytes) return nullptr;
    if (bytes->size() > 8192) throw std::invalid_argument("oversize outbox configuration");
    const auto config = nlohmann::json::parse(*bytes);
    if (config.at("version") != 1) throw UnsupportedSchema{};
    const auto& consumers = config.at("consumers");
    if (!identifier(config.at("source_namespace").get<std::string>()) ||
        !consumers.is_array() || consumers.empty() || consumers.size() > 8)
        throw std::invalid_argument("invalid outbox configuration");
    std::set<std::string> seen;
    for (const auto& consumer : consumers) {
        const auto id = consumer.get<std::string>();
        if (!identifier(id) || !seen.insert(id).second)
            throw std::invalid_argument("invalid outbox consumer");
    }
    return config;
}
inline bool registered(const nlohmann::json& config, const std::string& consumer) {
    if (config.is_null()) return false;
    const auto& list = config.at("consumers");
    return std::find(list.begin(), list.end(), nlohmann::json(consumer)) != list.end();
}
inline void canonical_reference(const DurableNotification& value, const std::optional<std::string>& bytes) {
    if (!bytes) throw std::invalid_argument("notification canonical journal reference is missing");
    const auto event = detail::journal_from_json(nlohmann::json::parse(*bytes));
    const auto& d = value.document;
    if (event.schema_version != trading_storage_schema_version ||
        event.event_id != d.at("canonical_event_id") || event.event_type != d.at("canonical_event_type") ||
        event.state_revision != d.at("aggregate_revision") || event.idempotency_key != d.at("canonical_event_key"))
        throw std::invalid_argument("notification canonical journal reference conflicts");
}
inline void validate_ack(const DurableNotification& value, const std::string& bytes) {
    const auto ack = nlohmann::json::parse(bytes);
    if (ack.at("source_namespace") != value.source_namespace ||
        ack.at("consumer_id") != value.consumer_id ||
        ack.at("notification_id") != value.notification_id ||
        ack.at("envelope_bytes") != value.bytes ||
        !identifier(ack.at("target_receipt_id").get<std::string>()) ||
        ack.at("target_revision").get<std::uint64_t>() == 0)
        throw std::invalid_argument("outbox ACK binding conflict");
}
inline std::uint64_t sequence(const std::optional<std::string>& bytes) {
    if (!bytes || bytes->empty() || bytes->size() > 20 ||
        bytes->find_first_not_of("0123456789") != std::string::npos)
        throw std::invalid_argument("invalid outbox sequence");
    return std::stoull(*bytes);
}
} // namespace detail::notifications

inline StorageResult TradingSystemStorage::UnitOfWork::register_history_consumer(
    const std::string& source_namespace, const std::string& consumer) {
    namespace n = detail::notifications;
    if (!n::identifier(source_namespace) || !n::identifier(consumer))
        return fail({StorageResultKind::INVALID_ARGUMENT, "invalid outbox source/consumer ID"});
    try {
        auto config = n::configuration(m_storage.m_outbox_meta.find("config", m_transaction));
        if (config.is_null()) {
            if (m_storage.m_outbox_meta.find("sequence", m_transaction))
                return fail({StorageResultKind::STORAGE_ERROR, "missing outbox manifest"});
            config = {{"version", 1}, {"source_namespace", source_namespace},
                      {"consumers", nlohmann::json::array({consumer})}};
            m_storage.m_outbox_meta.insert("sequence", "0", m_transaction);
        } else {
            if (config.at("source_namespace") != source_namespace)
                return fail({StorageResultKind::CONFLICT, "outbox source namespace is immutable"});
            if (n::registered(config, consumer)) return {StorageResultKind::DUPLICATE, {}};
            for (const auto& entry : config.at("consumers"))
                if (n::storage_key(entry.get<std::string>()) == n::storage_key(consumer))
                    return fail({StorageResultKind::CONFLICT, "consumer lookup key collision"});
            if (n::sequence(m_storage.m_outbox_meta.find("sequence", m_transaction)) != 0)
                return fail({StorageResultKind::INVALID_STATE,
                    "consumer set is frozen after first publication; rebuild requires a separate protocol"});
            if (config.at("consumers").size() == 8)
                return fail({StorageResultKind::INVALID_ARGUMENT, "outbox consumer limit is 8"});
            config["consumers"].push_back(consumer);
        }
        m_storage.m_outbox_meta.insert_or_assign("config", config.dump(), m_transaction);
        return {StorageResultKind::APPLIED, {}};
    } catch (const n::UnsupportedSchema& error) {
        return fail({StorageResultKind::UNSUPPORTED_SCHEMA, error.what()});
    } catch (const std::exception& error) {
        return fail({StorageResultKind::STORAGE_ERROR, error.what()});
    }
}

inline StorageResult TradingSystemStorage::UnitOfWork::append_notification(
    const JournalEvent& event, const std::string& type, const nlohmann::json& payload) {
    namespace n = detail::notifications;
    try {
        const auto config = n::configuration(m_storage.m_outbox_meta.find("config", m_transaction));
        if (config.is_null()) {
            if (m_storage.m_outbox_meta.find("sequence", m_transaction))
                return fail({StorageResultKind::STORAGE_ERROR, "missing outbox manifest"});
            return {StorageResultKind::APPLIED, {}}; // Legacy environments are explicitly opt-in.
        }
        if (!n::identifier(event.idempotency_key) || !n::identifier(event.event_type) ||
            !n::exact_numbers(payload))
            return fail({StorageResultKind::INVALID_ARGUMENT, "invalid canonical notification payload"});
        auto sequence = n::sequence(m_storage.m_outbox_meta.find("sequence", m_transaction));
        const auto payload_bytes = payload.dump();
        for (const auto& entry : config.at("consumers")) {
            if (sequence == std::numeric_limits<std::uint64_t>::max())
                return fail({StorageResultKind::INVALID_STATE, "outbox sequence exhausted"});
            const auto consumer = entry.get<std::string>();
            const auto id = n::identity(consumer, event.event_type, event.idempotency_key, event.state_revision);
            nlohmann::json envelope = {{"schema", "optionx.ts.notification/v1"},
                {"envelope_version", 1}, {"payload_version", 1}, {"payload_type", type},
                {"consumer_id", consumer}, {"source_namespace", config.at("source_namespace")},
                {"notification_id", id}, {"sequence", ++sequence},
                {"canonical_event_key", event.idempotency_key}, {"canonical_event_id", event.event_id},
                {"canonical_event_type", event.event_type}, {"aggregate_revision", event.state_revision},
                {"payload_bytes", payload_bytes.size()}, {"payload_digest", n::digest(payload_bytes)},
                {"payload", payload}};
            const auto bytes = envelope.dump();
            if (bytes.size() > notification_max_bytes)
                return fail({StorageResultKind::INVALID_ARGUMENT, "notification exceeds 16 KiB"});
            (void)n::parse(bytes);
            // Only validated canonical transitions reach this private operation.
            if (m_storage.m_outbox.find(n::storage_key(id), m_transaction))
                return fail({StorageResultKind::CONFLICT, "canonical notification identity already exists"});
            m_storage.m_outbox.insert(n::storage_key(id), bytes, m_transaction);
            if (!m_storage.m_outbox_pending.insert(n::pending_key(consumer, sequence), id, m_transaction))
                return fail({StorageResultKind::CONFLICT, "pending notification lookup key collision"});
        }
        m_storage.m_outbox_meta.insert_or_assign("sequence", std::to_string(sequence), m_transaction);
        return {StorageResultKind::APPLIED, {}};
    } catch (const n::UnsupportedSchema& error) {
        return fail({StorageResultKind::UNSUPPORTED_SCHEMA, error.what()});
    } catch (const std::exception& error) {
        return fail({StorageResultKind::STORAGE_ERROR, error.what()});
    }
}

inline StorageReadResult<DurableNotification> TradingSystemStorage::notification(const std::string& id) const {
    try {
        const auto bytes = m_outbox.find(detail::notifications::storage_key(id));
        if (!bytes) return {StorageResultKind::NOT_FOUND, {}, "notification not found"};
        auto value = detail::notifications::parse(*bytes);
        if (value.notification_id != id)
            return {StorageResultKind::CONFLICT, {}, "notification key mismatch"};
        detail::notifications::canonical_reference(value, m_journal.find(
            value.document.at("canonical_event_key").get<std::string>()));
        return {StorageResultKind::APPLIED, std::move(value), {}};
    } catch (const detail::notifications::UnsupportedSchema& error) {
        return {StorageResultKind::UNSUPPORTED_SCHEMA, {}, error.what()};
    } catch (const std::exception& error) {
        return {StorageResultKind::STORAGE_ERROR, {}, error.what()};
    }
}

inline StorageCollectionResult<DurableNotification> TradingSystemStorage::pending_notifications(
    const std::string& consumer, std::size_t max_items, std::size_t max_bytes) const {
    namespace n = detail::notifications;
    if (!n::identifier(consumer) || max_items == 0 || max_items > notification_page_max_items ||
        max_bytes == 0 || max_bytes > notification_page_max_bytes)
        return {StorageResultKind::INVALID_ARGUMENT, {}, "invalid notification page limits"};
    try {
        auto transaction = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        const auto config = n::configuration(m_outbox_meta.find("config", transaction));
        if (!n::registered(config, consumer))
            return {StorageResultKind::INVALID_ARGUMENT, {}, "unregistered history consumer"};
        const auto sequence = n::sequence(m_outbox_meta.find("sequence", transaction));
        StorageCollectionResult<DurableNotification> result{StorageResultKind::APPLIED, {}, {}};
        std::size_t used = 0;
        const auto prefix = n::pending_prefix(consumer);
        m_outbox_pending.for_each_range(prefix, prefix + "\xff",
            [&](const std::string& key, const std::string& id) {
                if (result.values.size() == max_items) return false;
                const auto bytes = m_outbox.find(n::storage_key(id), transaction);
                if (!bytes) throw std::invalid_argument("dangling outbox pending entry");
                auto value = n::parse(*bytes);
                n::canonical_reference(value, m_journal.find(
                    value.document.at("canonical_event_key").get<std::string>(), transaction));
                if (value.notification_id != id || value.consumer_id != consumer ||
                    value.source_namespace != config.at("source_namespace") ||
                    value.sequence > sequence || key != n::pending_key(consumer, value.sequence))
                    throw std::invalid_argument("outbox pending binding conflict");
                const auto ack = m_outbox_acks.find(n::storage_key(id), transaction);
                if (ack) {
                    n::validate_ack(value, *ack);
                    throw std::invalid_argument("acked notification remains pending");
                }
                if (bytes->size() > max_bytes - used) {
                    if (result.values.empty())
                        result = {StorageResultKind::INVALID_ARGUMENT, {}, "page cannot hold first envelope"};
                    return false;
                }
                used += bytes->size();
                result.values.push_back(std::move(value));
                return true;
            }, transaction);
        return result;
    } catch (const n::UnsupportedSchema& error) {
        return {StorageResultKind::UNSUPPORTED_SCHEMA, {}, error.what()};
    } catch (const std::exception& error) {
        return {StorageResultKind::STORAGE_ERROR, {}, error.what()};
    }
}

inline StorageResult TradingSystemStorage::UnitOfWork::acknowledge_notification(const ProjectionReceipt& receipt) {
    namespace n = detail::notifications;
    if (!n::identifier(receipt.consumer_id) || !n::identifier(receipt.source_namespace) ||
        receipt.notification_id.empty() ||
        !n::identifier(receipt.target_receipt_id) || receipt.target_revision == 0 ||
        receipt.envelope_bytes.size() > notification_max_bytes)
        return fail({StorageResultKind::INVALID_ARGUMENT, "invalid projection receipt"});
    try {
        const auto config = n::configuration(m_storage.m_outbox_meta.find("config", m_transaction));
        if (!n::registered(config, receipt.consumer_id) ||
            config.at("source_namespace") != receipt.source_namespace)
            return fail({StorageResultKind::CONFLICT, "receipt targets foreign source/consumer"});
        const auto key_id = n::storage_key(receipt.notification_id);
        const auto bytes = m_storage.m_outbox.find(key_id, m_transaction);
        if (!bytes) return fail({StorageResultKind::NOT_FOUND, "notification not found"});
        const auto value = n::parse(*bytes);
        n::canonical_reference(value, m_storage.m_journal.find(
            value.document.at("canonical_event_key").get<std::string>(), m_transaction));
        if (value.notification_id != receipt.notification_id || value.consumer_id != receipt.consumer_id ||
            value.source_namespace != receipt.source_namespace || *bytes != receipt.envelope_bytes)
            return fail({StorageResultKind::CONFLICT, "receipt envelope conflicts with canonical notification"});
        const auto ack = n::receipt_json(receipt).dump();
        const auto existing = m_storage.m_outbox_acks.find(key_id, m_transaction);
        if (existing) {
            n::validate_ack(value, *existing);
            if (*existing != ack)
                return fail({StorageResultKind::CONFLICT, "immutable target receipt conflict"});
            if (m_storage.m_outbox_pending.find(n::pending_key(receipt.consumer_id, value.sequence), m_transaction))
                return fail({StorageResultKind::STORAGE_ERROR, "acked notification is still pending"});
            return {StorageResultKind::DUPLICATE, {}};
        }
        const auto key = n::pending_key(receipt.consumer_id, value.sequence);
        const auto pending = m_storage.m_outbox_pending.find(key, m_transaction);
        if (!pending || *pending != receipt.notification_id)
            return fail({StorageResultKind::STORAGE_ERROR, "missing pending notification binding"});
        m_storage.m_outbox_acks.insert(key_id, ack, m_transaction);
        m_storage.m_outbox_pending.erase(key, m_transaction);
        return {StorageResultKind::APPLIED, {}};
    } catch (const n::UnsupportedSchema& error) {
        return fail({StorageResultKind::UNSUPPORTED_SCHEMA, error.what()});
    } catch (const std::exception& error) {
        return fail({StorageResultKind::STORAGE_ERROR, error.what()});
    }
}
} // namespace optionx::trading_system
#endif
