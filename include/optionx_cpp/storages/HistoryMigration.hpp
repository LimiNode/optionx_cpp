#pragma once
#ifndef OPTIONX_HEADER_STORAGES_HISTORY_MIGRATION_HPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_HISTORY_MIGRATION_HPP_INCLUDED

/// \file HistoryMigration.hpp
/// \brief Explicit, offline v1 history copies into new v2 environments.

#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace optionx::storage {

    /// \class HistoryMigration
    /// \brief Copies one closed standard-layout history at a time; never upgrades in place.
    class HistoryMigration {
    public:
        /// \brief A successful result describes a fully published destination.
        struct Result {
            StorageStatus status = StorageStatus::DB_ERROR;
            std::size_t records = 0;
            std::string message;

            bool ok() const noexcept { return status == StorageStatus::SUCCESS; }
        };

        /// \brief Rebuilds the trade and correlation indexes from v1 snapshots.
        static Result copy_trades_v1(
                const std::filesystem::path& source,
                const std::filesystem::path& destination) {
            return copy_v1<TradeRecordDB>(source, destination, "trade_records", "trade_record_meta");
        }

        /// \brief Rebuilds the signal and full-width trade-link indexes.
        static Result copy_signals_v1(
                const std::filesystem::path& source,
                const std::filesystem::path& destination) {
            return copy_v1<SignalRecordDB>(source, destination, "signal_records", "signal_record_meta");
        }

    private:
        // Both v1 metadata tables stored this native layout, including ABI padding.
        struct MetaV1 {
            std::uint64_t db_version;
            std::uint32_t next_id;
            std::int64_t last_update_ms;
        };

        template<class Database>
        static Result copy_v1(
                const std::filesystem::path& source,
                const std::filesystem::path& destination,
                const char* records_name, const char* meta_name) {
            namespace fs = std::filesystem;
            try {
                if (!source.is_absolute() || !destination.is_absolute() ||
                    !fs::is_directory(source) || destination.filename().empty() ||
                    fs::exists(destination) || !fs::is_directory(destination.parent_path())) {
                    return {StorageStatus::INVALID_ARGUMENT, 0,
                            "Expected an absolute source directory and a fresh absolute destination"};
                }
                const auto input = fs::canonical(source);
                const auto output = fs::canonical(destination.parent_path()) / destination.filename();
                for (auto parent = output.parent_path(); ; parent = parent.parent_path()) {
                    if (fs::equivalent(parent, input)) {
                        return {StorageStatus::INVALID_ARGUMENT, 0, "Destination inside source"};
                    }
                    if (parent == parent.root_path()) break;
                }
                auto config = Database::default_config();
                config.relative_to_exe = false;
                config.pathname = input.string();
                config.read_only = true;
                const auto connection = mdbxc::Connection::create(config);
                mdbxc::ValueTable<MetaV1> meta(connection, meta_name);
                mdbxc::KeyValueTable<std::uint64_t, std::vector<std::uint8_t>> rows(
                    connection, records_name);
                auto read = connection->transaction(mdbxc::TransactionMode::READ_ONLY);
                const auto legacy = meta.get(read);
                if (legacy.db_version != 1 || !legacy.next_id) {
                    return {StorageStatus::INVALID_ARGUMENT, 0, "Expected valid v1 metadata"};
                }

                auto staging = output;
                staging += ".migrating";
                if (!fs::create_directory(staging)) {
                    return {StorageStatus::CONFLICT, 0, "Migration staging directory already exists"};
                }
                std::size_t count = 0;
                {
                    config.read_only = false;
                    config.pathname = staging.string();
                    Database db(config);
                    if (!db.is_open()) throw std::runtime_error("Cannot create v2 history");
                    auto write = db.m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
                    rows.for_each_range(0, (std::numeric_limits<std::uint64_t>::max)(),
                        [&](std::uint64_t key, const std::vector<std::uint8_t>& bytes) {
                            std::uint16_t version = 0;
                            if (bytes.size() >= sizeof(std::uint32_t) + sizeof(version)) {
                                std::memcpy(&version, bytes.data() + sizeof(std::uint32_t), sizeof(version));
                            }
                            if (version != 1) throw std::runtime_error("Expected v1 record");
                            copy_row(db, key, bytes, write.handle());
                            ++count;
                            return true;
                        }, read);
                    if (count != rows.count(read) || count != db.m_records->count(write)) {
                        throw std::runtime_error("History count mismatch");
                    }
                    auto updated = db.m_meta->get(write);
                    updated.last_update_ms = legacy.last_update_ms;
                    if constexpr (std::is_same_v<Database, TradeRecordDB>) {
                        // Deleted and reserved v1 IDs may be absent from every index.
                        updated.next_trade_uid = TradeId{1} << 32;
                    } else {
                        updated.next_signal_id = legacy.next_id;
                    }
                    db.m_meta->set(updated, write);
                    write.commit();
                }
                read.commit();
                if (fs::exists(output)) return {StorageStatus::CONFLICT, 0, "Destination appeared"};
                fs::rename(staging, output);
                return {StorageStatus::SUCCESS, count, {}};
            } catch (const std::exception& ex) {
                return {StorageStatus::DB_ERROR, 0, ex.what()};
            }
        }

        static void copy_row(TradeRecordDB& db, std::uint64_t key,
                             const std::vector<std::uint8_t>& bytes, MDBX_txn* txn) {
            auto record = TradeRecord::from_bytes(bytes.data(), bytes.size());
            const auto minute = detail::timestamp_ms_to_unix_minutes(detail::selected_timestamp_ms(record));
            if (!record.trade_id ||
                detail::make_composite_key(minute, static_cast<std::uint32_t>(record.trade_id)) != key ||
                db.m_trade_id_index->contains(record.trade_id, txn)) {
                throw std::runtime_error("Invalid v1 trade key or duplicate trade_id");
            }
            const auto result = db.upsert_in_transaction(std::move(record), txn);
            if (!result.ok()) throw std::runtime_error(result.message);
        }

        static void copy_row(SignalRecordDB& db, std::uint64_t key,
                             const std::vector<std::uint8_t>& bytes, MDBX_txn* txn) {
            const auto record = SignalRecord::from_bytes(bytes.data(), bytes.size());
            const auto minute = signal_detail::timestamp_ms_to_unix_minutes(
                signal_detail::selected_timestamp_ms(record));
            if (!record.signal_id || signal_detail::make_composite_key(minute, record.signal_id) != key ||
                db.m_signal_id_index->contains(record.signal_id, txn)) {
                throw std::runtime_error("Invalid v1 signal key or duplicate signal_id");
            }
            std::string conflict;
            if (db.trade_id_conflicts_no_lock(record, txn, &conflict)) {
                throw std::runtime_error(conflict);
            }
            db.store_record_no_lock(record, txn);
        }
    };

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_HISTORY_MIGRATION_HPP_INCLUDED
