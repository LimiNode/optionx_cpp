#pragma once
#ifndef OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_DB_IPP_INCLUDED
#define OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_DB_IPP_INCLUDED

/// \file TradeRecordDB.ipp
/// \brief Inline implementation of TradeRecordDB.

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <limits>
#include <utility>

#include <time_shield.hpp>

#include <optionx_cpp/utils.hpp>

namespace optionx::storage {

    inline mdbxc::Config TradeRecordDB::default_config() {
        mdbxc::Config config;
        config.pathname = OPTIONX_TRADE_RECORD_DB_FILE;
        config.max_dbs = 4;
        config.no_subdir = false;
        config.relative_to_exe = true;
        return config;
    }

    inline TradeRecordDB::TradeRecordDB()
        : TradeRecordDB(default_config()) {}

    inline TradeRecordDB::TradeRecordDB(
        mdbxc::Config config,
        std::string records_table,
        std::string uid_index_table,
        std::string trade_id_index_table,
        std::string meta_table)
        : m_config(std::move(config)),
          m_records_table_name(std::move(records_table)),
          m_uid_index_table_name(std::move(uid_index_table)),
          m_trade_id_index_table_name(std::move(trade_id_index_table)),
          m_meta_table_name(std::move(meta_table)) {
        open();
    }

    inline TradeRecordDB::~TradeRecordDB() {
        shutdown();
    }

    inline bool TradeRecordDB::is_open() const {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        return is_open_no_lock();
    }

    inline TradeId TradeRecordDB::get_trade_id() {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            if (!is_open_no_lock()) return 0;
            if (m_read_only) return 0;

            auto txn = m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
            const auto trade_id = reserve_trade_id_no_lock(txn.handle());
            if (trade_id == 0) return 0;
            update_last_update_no_lock(txn.handle());
            txn.commit();
            return trade_id;
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB trade_id database error: ", ex);
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB trade_id error: ", ex);
        }
        return 0;
    }

    inline bool TradeRecordDB::assign_trade_id(TradeRequest& request) {
        if (request.trade_id > 0) return true;
        request.trade_id = get_trade_id();
        return request.trade_id > 0;
    }

    inline std::int64_t TradeRecordDB::get_trade_uid() {
        const auto trade_id = get_trade_id();
        if (trade_id > static_cast<TradeId>((std::numeric_limits<std::int64_t>::max)())) return 0;
        return static_cast<std::int64_t>(trade_id);
    }

    inline bool TradeRecordDB::assign_trade_uid(TradeRequest& request) {
        return assign_trade_id(request);
    }

    inline TradeRecordDBWriteResult TradeRecordDB::upsert(TradeRecord record) {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return upsert_no_lock(std::move(record), WriteMode::UPSERT);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB upsert database error: ", ex);
            return detail::write_error(TradeRecordDBStatus::DB_ERROR, std::move(record), ex.what());
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB upsert error: ", ex);
            return detail::write_error(TradeRecordDBStatus::DB_ERROR, std::move(record), ex.what());
        }
    }

    inline TradeRecordDBWriteResult TradeRecordDB::reconcile_history(TradeRecord row) {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return upsert_no_lock(std::move(row), WriteMode::HISTORY);
        } catch (const std::exception& ex) {
            return detail::write_error(TradeRecordDBStatus::DB_ERROR, std::move(row), ex.what());
        }
    }

    inline TradeRecordDBBatchWriteResult TradeRecordDB::upsert_batch(
            const std::vector<TradeRecord>& records) {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        if (!is_open_no_lock()) {
            return detail::list_error(TradeRecordDBStatus::NOT_OPEN, "TradeRecordDB is not open");
        }
        if (m_read_only) {
            return detail::list_error(TradeRecordDBStatus::READ_ONLY, "TradeRecordDB is read-only");
        }
        try {
            TradeRecordDBBatchWriteResult result;
            result.status = TradeRecordDBStatus::SUCCESS;
            if (records.empty()) return result;
            result.records.reserve(records.size());
            auto txn = m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
            for (const auto& record : records) {
                auto row = upsert_in_transaction(record, txn.handle());
                if (!row.ok()) {
                    return detail::list_error(row.status,
                        "Record " + std::to_string(result.records.size()) + ": " + row.message);
                }
                result.records.push_back(std::move(row.record));
            }
            txn.commit();
            return result;
        } catch (const std::exception& ex) {
            return detail::list_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        }
    }

    inline TradeRecordDBWriteResult TradeRecordDB::write(TradeRecord record) {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return upsert_no_lock(std::move(record), WriteMode::REQUIRE_ID);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB write database error: ", ex);
            return detail::write_error(TradeRecordDBStatus::DB_ERROR, std::move(record), ex.what());
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB write error: ", ex);
            return detail::write_error(TradeRecordDBStatus::DB_ERROR, std::move(record), ex.what());
        }
    }

    inline TradeRecordDBReadResult TradeRecordDB::find_by_trade_id(TradeId trade_id) const {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return find_by_trade_id_no_lock(trade_id);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_by_trade_id database error: ", ex);
            return detail::read_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_by_trade_id error: ", ex);
            return detail::read_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        }
    }

    inline TradeRecordDBReadResult TradeRecordDB::find_by_uid(std::int64_t unique_id) const {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return find_by_uid_no_lock(unique_id);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_by_uid database error: ", ex);
            return detail::read_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_by_uid error: ", ex);
            return detail::read_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        }
    }

    inline TradeRecordDBListResult TradeRecordDB::find_by_timestamp(std::int64_t timestamp_ms) const {
        return find_range(timestamp_ms, timestamp_ms);
    }

    inline TradeRecordDBListResult TradeRecordDB::find_range(std::int64_t start_ms, std::int64_t stop_ms) const {
        if (start_ms < 0 || stop_ms < 0) {
            return detail::list_error(TradeRecordDBStatus::INVALID_ARGUMENT, "TradeRecord timestamp range is invalid");
        }
        TradeRecordQuery query;
        query.selection.range_mode = TimeRangeMode::CLOSED;
        query.selection.start_ms = start_ms;
        query.selection.stop_ms = stop_ms;
        return find_records(query);
    }

    inline TradeRecordDBListResult TradeRecordDB::find_records(const optionx::TradeRecordQuery& query) const {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return find_records_no_lock(query);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_records database error: ", ex);
            return detail::list_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB find_records error: ", ex);
            return detail::list_error(TradeRecordDBStatus::DB_ERROR, ex.what());
        }
    }

    inline TradeRecordDBStatsResult TradeRecordDB::get_stats(const TradeStatsQuery& query) const {
        if (!query.valid()) return {TradeRecordDBStatus::INVALID_ARGUMENT, {}, "Invalid statistics query"};
        try {
            std::unique_lock<std::mutex> lock(m_db_mutex);
            if (!is_open_no_lock()) return {TradeRecordDBStatus::NOT_OPEN, {}, "TradeRecordDB is not open"};
            auto stats = TradeStatsCalculator::calculate(query, [&](auto&& accept) {
                // Arbitrary converters may re-enter this DB. Freeze only their input
                // rows; ordinary queries stream into the calculator under one snapshot.
                const bool external = query.needs_valuation() &&
                    (query.config.convert || query.config.convert_currency);
                std::vector<TradeRecord> deferred;
                visit_selected_no_lock(query.selection, [&](std::uint64_t, const TradeRecord& rec) {
                    if (external) deferred.push_back(rec);
                    else accept(rec);
                    return true;
                });
                lock.unlock();
                for (const auto& rec : deferred) accept(rec);
            });
            return {TradeRecordDBStatus::SUCCESS, std::move(stats), {}};
        } catch (const std::invalid_argument& ex) {
            return {TradeRecordDBStatus::INVALID_ARGUMENT, {}, ex.what()};
        } catch (const std::exception& ex) {
            return {TradeRecordDBStatus::DB_ERROR, {}, ex.what()};
        } catch (...) {
            return {TradeRecordDBStatus::DB_ERROR, {}, "Statistics converter failed"};
        }
    }

    inline std::vector<optionx::TradeRecord> TradeRecordDB::find_records_vector(const optionx::TradeRecordQuery& query) const {
        auto result = find_records(query);
        if (!result.ok()) {
            return {};
        }
        return std::move(result.records);
    }

    inline TradeRecordDBListResult TradeRecordDB::find_today(
            std::int64_t now_ms,
            const optionx::TradeTimeZone& time_zone) const {
        return find_day(now_ms, time_zone);
    }

    inline TradeRecordDBListResult TradeRecordDB::find_today(
            std::int64_t now_ms,
            std::int64_t time_zone_sec) const {
        return find_today(now_ms, optionx::TradeTimeZone::fixed_offset(time_zone_sec));
    }

    inline TradeRecordDBListResult TradeRecordDB::find_day(
            std::int64_t day_start_ms,
            const optionx::TradeTimeZone& time_zone) const {
        TradeRecordQuery query;
        query.selection.range_mode = TimeRangeMode::HALF_OPEN;
        query.selection.time_zone = time_zone;
        query.selection.start_ms = time_zone.start_of_local_day_utc_ms(day_start_ms);
        query.selection.stop_ms = time_zone.next_local_day_start_utc_ms(day_start_ms);
        return find_records(query);
    }

    inline TradeRecordDBListResult TradeRecordDB::find_day(
            std::int64_t day_start_ms,
            std::int64_t time_zone_sec) const {
        return find_day(day_start_ms, optionx::TradeTimeZone::fixed_offset(time_zone_sec));
    }

    inline TradeRecordDBStatus TradeRecordDB::erase_by_trade_id(TradeId trade_id) {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return erase_by_trade_id_no_lock(trade_id);
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB erase_by_trade_id database error: ", ex);
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB erase_by_trade_id error: ", ex);
        }
        return TradeRecordDBStatus::DB_ERROR;
    }

    inline TradeRecordDBStatus TradeRecordDB::clear() {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            return clear_no_lock();
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB clear database error: ", ex);
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB clear error: ", ex);
        }
        return TradeRecordDBStatus::DB_ERROR;
    }

    inline std::size_t TradeRecordDB::count() const {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            if (!is_open_no_lock()) return 0;
            return m_records->count();
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB count database error: ", ex);
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB count error: ", ex);
        }
        return 0;
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_upsert(TradeRecord record, write_callback_t callback) {
        return enqueue_command([this, record = std::move(record), callback = std::move(callback)]() mutable {
            auto result = upsert(std::move(record));
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_write(TradeRecord record, write_callback_t callback) {
        return enqueue_command([this, record = std::move(record), callback = std::move(callback)]() mutable {
            auto result = write(std::move(record));
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_find_by_trade_id(TradeId trade_id, read_callback_t callback) {
        return enqueue_command([this, trade_id, callback = std::move(callback)]() mutable {
            auto result = find_by_trade_id(trade_id);
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_find_by_uid(
        std::int64_t unique_id,
        read_callback_t callback) {
        return enqueue_command([this, unique_id, callback = std::move(callback)]() mutable {
            auto result = find_by_uid(unique_id);
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_find_by_timestamp(
        std::int64_t timestamp_ms,
        list_callback_t callback) {
        return enqueue_command([this, timestamp_ms, callback = std::move(callback)]() mutable {
            auto result = find_by_timestamp(timestamp_ms);
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_find_range(
        std::int64_t start_ms,
        std::int64_t stop_ms,
        list_callback_t callback) {
        return enqueue_command([this, start_ms, stop_ms, callback = std::move(callback)]() mutable {
            auto result = find_range(start_ms, stop_ms);
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_find_records(optionx::TradeRecordQuery query, list_callback_t callback) {
        return enqueue_command([this, query = std::move(query), callback = std::move(callback)]() mutable {
            auto result = find_records(query);
            enqueue_callback([callback = std::move(callback), result = std::move(result)]() mutable {
                if (callback) callback(std::move(result));
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_erase_by_trade_id(TradeId trade_id, status_callback_t callback) {
        return enqueue_command([this, trade_id, callback = std::move(callback)]() mutable {
            auto status = erase_by_trade_id(trade_id);
            enqueue_callback([callback = std::move(callback), status]() mutable {
                if (callback) callback(status);
            });
        });
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_clear(status_callback_t callback) {
        return enqueue_command([this, callback = std::move(callback)]() mutable {
            auto status = clear();
            enqueue_callback([callback = std::move(callback), status]() mutable {
                if (callback) callback(status);
            });
        });
    }

    inline bool TradeRecordDB::run() {
        if (!is_open()) return false;
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            if (!m_accepting || m_worker_running) return false;
            m_worker_stop = false;
            m_worker_running = true;
        }

        try {
            m_worker_thread = std::thread([this]() { worker_loop(); });
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB worker start error: ", ex);
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            m_worker_running = false;
            return false;
        }
        return true;
    }

    inline void TradeRecordDB::process() {
        if (!worker_running()) {
            drain_work_on_caller();
        }
        deliver_callbacks();
    }

    inline void TradeRecordDB::flush() {
        if (worker_running()) {
            std::unique_lock<std::mutex> lock(m_queue_mutex);
            m_idle_cv.wait(lock, [this]() {
                return m_work_queue.empty() && m_active_work == 0;
            });
        } else {
            drain_work_on_caller();
        }
        deliver_callbacks();
    }

    inline void TradeRecordDB::shutdown() {
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            if (!m_accepting && !m_worker_running && !m_open) return;
            m_accepting = false;
            m_worker_stop = true;
        }
        m_work_cv.notify_all();

        if (m_worker_thread.joinable()) {
            m_worker_thread.join();
        }
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            m_worker_running = false;
        }

        drain_work_on_caller();
        deliver_callbacks();

        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            m_records.reset();
            m_uid_index.reset();
            m_trade_id_index.reset();
            m_meta.reset();
            if (m_connection && m_connection->is_connected()) {
                m_connection->shutdown();
            }
            m_connection.reset();
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB shutdown database error: ", ex);
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB shutdown error: ", ex);
        }
        m_open = false;
    }

    inline void TradeRecordDB::open() {
        std::lock_guard<std::mutex> lock(m_db_mutex);
        try {
            if (m_config.max_dbs < 4) {
                m_config.max_dbs = 4;
            }
            m_read_only = m_config.read_only;
            m_connection = mdbxc::Connection::create(m_config);
            m_records = std::make_unique<records_table_t>(m_connection, m_records_table_name);
            m_uid_index = std::make_unique<uid_index_table_t>(m_connection, m_uid_index_table_name);
            m_trade_id_index = std::make_unique<trade_id_index_table_t>(m_connection, m_trade_id_index_table_name);
            m_meta = std::make_unique<meta_table_t>(m_connection, m_meta_table_name);
            auto txn = m_connection->transaction(m_read_only
                ? mdbxc::TransactionMode::READ_ONLY : mdbxc::TransactionMode::WRITABLE);
            init_meta_no_lock(txn.handle());
            txn.commit();
            m_open = true;
        } catch (const mdbxc::MdbxException& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB connection error: ", ex);
            m_open = false;
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB initialization error: ", ex);
            m_open = false;
        }
    }

    inline bool TradeRecordDB::is_open_no_lock() const noexcept {
        return m_open && m_connection && m_connection->is_connected() &&
               m_records && m_uid_index && m_trade_id_index && m_meta;
    }

    inline void TradeRecordDB::init_meta_no_lock(MDBX_txn* txn) {
        TradeRecordDBMeta meta;
        if (m_meta->try_get(meta, txn)) {
            if (meta.db_version != TradeRecordDBMeta{}.db_version) {
                throw std::runtime_error("Unsupported TradeRecordDB schema; migrate v1 offline");
            }
            return;
        }
        if (m_read_only || !m_records->empty(txn) || !m_uid_index->empty(txn) ||
            !m_trade_id_index->empty(txn)) {
            throw std::runtime_error("Missing TradeRecordDB metadata");
        }
        m_meta->set(meta, txn);
    }

    inline void TradeRecordDB::update_last_update_no_lock(MDBX_txn* txn) {
        auto meta = m_meta->get(txn);
        meta.last_update_ms = time_shield::timestamp_ms();
        m_meta->set(meta, txn);
    }

    inline TradeId TradeRecordDB::reserve_trade_id_no_lock(MDBX_txn* txn) {
        auto meta = m_meta->get(txn);
        const auto candidate = meta.next_trade_uid;
        if (!candidate || m_trade_id_index->contains(candidate, txn)) return 0;
        // Unsigned overflow produces the permanent exhaustion sentinel, never ID 1.
        meta.next_trade_uid = candidate + 1;
        m_meta->set(meta, txn);
        return candidate;
    }

    inline void TradeRecordDB::bump_next_trade_id_no_lock(TradeId used_trade_id, MDBX_txn* txn) {
        auto meta = m_meta->get(txn);
        if (meta.next_trade_uid && meta.next_trade_uid <= used_trade_id) {
            meta.next_trade_uid = used_trade_id + 1;
            m_meta->set(meta, txn);
        }
    }

    inline TradeRecordDBWriteResult TradeRecordDB::upsert_no_lock(
        TradeRecord record, WriteMode mode) {
        if (!is_open_no_lock()) {
            return detail::write_error(
                TradeRecordDBStatus::NOT_OPEN, std::move(record), "TradeRecordDB is not open");
        }
        if (m_read_only) {
            return detail::write_error(
                TradeRecordDBStatus::READ_ONLY, std::move(record), "TradeRecordDB is read-only");
        }
        if (mode == WriteMode::REQUIRE_ID && record.trade_id == 0) {
            return detail::write_error(
                TradeRecordDBStatus::INVALID_ARGUMENT, std::move(record), "TradeRecord trade_id is required");
        }
        auto txn = m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
        auto result = upsert_in_transaction(std::move(record), txn.handle(), mode);
        if (result.ok()) txn.commit();
        return result;
    }

    inline TradeRecordDBWriteResult TradeRecordDB::upsert_in_transaction(
        TradeRecord record, MDBX_txn* txn, WriteMode mode) {

        const bool history = mode == WriteMode::HISTORY;
        if (history && (record.account_id == 0 || record.platform_type == PlatformType::UNKNOWN ||
                        record.account_type == AccountType::UNKNOWN ||
                        (!record.trade_id && record.unique_id <= 0 && !record.has_broker_identity()))) {
            return detail::write_error(
                TradeRecordDBStatus::INVALID_ARGUMENT, std::move(record),
                "History requires a scoped execution or request key; use find_records for candidates");
        }
        TradeId selected_trade_id = record.trade_id;

        if (record.unique_id > 0) {
            const auto existing_composite = m_uid_index->find(record.unique_id, txn);
            if (existing_composite) {
                const auto existing_record = m_records->find(*existing_composite, txn);
                if (existing_record && existing_record->unique_id == record.unique_id) {
                    const auto& original = *existing_record;
                    if ((selected_trade_id && selected_trade_id != original.trade_id) ||
                        (!history && !selected_trade_id && detail::conflicting_correlation(record, original))) {
                        return detail::write_error(
                            TradeRecordDBStatus::INVALID_ARGUMENT, std::move(record),
                            "Correlation ID conflicts with an existing trade");
                    }
                    selected_trade_id = original.trade_id;
                } else {
                    m_uid_index->erase(record.unique_id, txn);
                }
            }
        }

        if ((!selected_trade_id || history) && record.has_broker_identity() &&
            !resolve_broker_identity_no_lock(record, selected_trade_id, txn, mode)) {
            return detail::write_error(
                TradeRecordDBStatus::INVALID_ARGUMENT, std::move(record),
                "Broker identity is ambiguous, incomplete or conflicts with trade evidence; supply trade_id");
        }

        if (selected_trade_id == 0) {
            selected_trade_id = reserve_trade_id_no_lock(txn);
            if (selected_trade_id == 0) {
                return detail::write_error(
                    TradeRecordDBStatus::DB_ERROR,
                    std::move(record),
                    "TradeRecordDB could not reserve a trade_id");
            }
        }
        const auto existing_composite_opt = m_trade_id_index->find(selected_trade_id, txn);
        std::optional<TradeRecord> old_record;
        if (existing_composite_opt) {
            old_record = m_records->find(*existing_composite_opt, txn);
            if (!old_record || old_record->trade_id != selected_trade_id) {
                return detail::write_error(
                    TradeRecordDBStatus::DB_ERROR, std::move(record),
                    "TradeRecord trade_id index mismatch");
            }
            if (history && !detail::merge_history_row(record, *old_record)) {
                return detail::write_error(
                    TradeRecordDBStatus::INVALID_ARGUMENT, std::move(record),
                    "History conflicts with existing trade evidence or settlement");
            }
            if (history && record.to_bytes() == old_record->to_bytes()) {
                return detail::write_success(std::move(record));
            }
        }
        const auto ts_ms = detail::selected_timestamp_ms(record);
        const auto unix_minutes = detail::timestamp_ms_to_unix_minutes(ts_ms);
        const auto new_composite_key = detail::make_composite_key(
            unix_minutes, static_cast<std::uint32_t>(selected_trade_id));

        // A minute and 32-bit suffix identify a slot, not necessarily this trade.
        if (!existing_composite_opt || *existing_composite_opt != new_composite_key) {
            const auto occupant = m_records->find(new_composite_key, txn);
            if (occupant) {
                return detail::write_error(
                    TradeRecordDBStatus::CONFLICT, std::move(record),
                    "TradeRecord primary key already occupied; check minute and full trade_id");
            }
        }
        if (existing_composite_opt) {
            if (old_record->unique_id > 0 &&
                old_record->unique_id != record.unique_id &&
                m_uid_index->find(old_record->unique_id, txn) == *existing_composite_opt) {
                m_uid_index->erase(old_record->unique_id, txn);
            }
            if (*existing_composite_opt != new_composite_key) {
                m_records->erase(*existing_composite_opt, txn);
            }
        }

        // A rejected write must not expose an ID from a rolled-back reservation.
        record.trade_id = selected_trade_id;
        m_records->insert_or_assign(new_composite_key, record, txn);
        if (record.unique_id > 0) {
            m_uid_index->insert_or_assign(record.unique_id, new_composite_key, txn);
        }
        m_trade_id_index->insert_or_assign(selected_trade_id, new_composite_key, txn);
        bump_next_trade_id_no_lock(selected_trade_id, txn);
        update_last_update_no_lock(txn);

        return detail::write_success(std::move(record));
    }

    inline TradeRecordDBReadResult TradeRecordDB::find_by_trade_id_no_lock(TradeId trade_id) const {
        if (!is_open_no_lock()) {
            return detail::read_error(TradeRecordDBStatus::NOT_OPEN, "TradeRecordDB is not open");
        }
        if (trade_id == 0) {
            return detail::read_error(TradeRecordDBStatus::INVALID_ARGUMENT, "TradeRecord trade_id is required");
        }
        auto txn = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        const auto composite_opt = m_trade_id_index->find(trade_id, txn);
        if (!composite_opt) {
            txn.commit();
            return detail::read_error(TradeRecordDBStatus::NOT_FOUND, "TradeRecord was not found");
        }

        const auto record = m_records->find(*composite_opt, txn);
        txn.commit();
        if (!record || record->trade_id != trade_id) {
            return detail::read_error(TradeRecordDBStatus::DB_ERROR, "TradeRecord trade_id index mismatch");
        }

        TradeRecordDBReadResult result;
        result.status = TradeRecordDBStatus::SUCCESS;
        result.record = *record;
        result.found = true;
        return result;
    }

    inline TradeRecordDBReadResult TradeRecordDB::find_by_uid_no_lock(std::int64_t unique_id) const {
        if (!is_open_no_lock()) {
            return detail::read_error(TradeRecordDBStatus::NOT_OPEN, "TradeRecordDB is not open");
        }
        if (unique_id <= 0) {
            return detail::read_error(
                TradeRecordDBStatus::INVALID_ARGUMENT,
                "TradeRecord unique_id is required");
        }

        auto txn = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);
        const auto composite_opt = m_uid_index->find(unique_id, txn);
        if (!composite_opt) {
            txn.commit();
            return detail::read_error(
                TradeRecordDBStatus::NOT_FOUND,
                "TradeRecord UID index entry was not found");
        }

        const auto record = m_records->find(*composite_opt, txn);
        txn.commit();
        if (!record) {
            return detail::read_error(
                TradeRecordDBStatus::NOT_FOUND,
                "TradeRecord UID index points to missing record");
        }
        if (record->unique_id != unique_id) {
            return detail::read_error(
                TradeRecordDBStatus::NOT_FOUND,
                "TradeRecord UID index points to a different unique_id");
        }

        TradeRecordDBReadResult result;
        result.status = TradeRecordDBStatus::SUCCESS;
        result.record = *record;
        result.found = true;
        return result;
    }

    template<class Visit>
    inline void TradeRecordDB::visit_selected_no_lock(
            const TradeRecordSelection& selection, Visit&& visit) const {
        // Only AUTO and positive placement bounds align with the canonical key.
        const bool indexed = selection.resolved_range_mode() != TimeRangeMode::NONE &&
            detail::in_minute_order(selection);
        const auto first = indexed ? detail::make_composite_key(
            detail::timestamp_ms_to_unix_minutes(selection.start_ms), 0) : 0;
        const auto last = indexed ? detail::make_composite_key(
            detail::timestamp_ms_to_unix_minutes(selection.stop_ms), UINT32_MAX) : UINT64_MAX;
        auto txn = m_connection->transaction(mdbxc::TransactionMode::READ_ONLY);

        // A projected view uses one snapshot for both the anchor and the result.
        std::int64_t stale_border = 0;
        if (selection.fix_stale_status) {
            const auto population = TradeRecordStatusFixer::population(selection);
            std::int64_t latest = 0;
            m_records->for_each_range(first, last, [&](std::uint64_t, const TradeRecord& rec) {
                if (is_terminal_trade_state(rec.trade_state) && rec.close_date > latest &&
                    TradeRecordFilterMatcher::match(rec, population)) {
                    latest = rec.close_date;
                }
                return true;
            }, txn);
            stale_border = TradeRecordStatusFixer::border(selection, latest);
        }

        m_records->for_each_range(first, last, [&](std::uint64_t key, const TradeRecord& rec) {
            const auto accept = [&](const TradeRecord& row) {
                return !TradeRecordFilterMatcher::match(row, selection) || visit(key, row);
            };
            if (!TradeRecordStatusFixer::is_stale(rec, stale_border)) return accept(rec);
            auto copy = rec;
            copy.trade_state = TradeState::CHECK_ERROR;
            return accept(copy);
        }, txn);
        txn.commit();
    }

    inline TradeRecordDBListResult TradeRecordDB::find_records_no_lock(const TradeRecordQuery& query) const {
        if (!is_open_no_lock()) {
            return detail::list_error(TradeRecordDBStatus::NOT_OPEN, "TradeRecordDB is not open");
        }
        const auto& selection = query.selection;
        if (!selection.valid()) {
            return detail::list_error(TradeRecordDBStatus::INVALID_ARGUMENT, "Invalid trade record selection");
        }
        TradeRecordDBListResult result;
        result.status = TradeRecordDBStatus::SUCCESS;
        auto& rows = result.records;
        const auto before = [&](const TradeRecord& a, const TradeRecord& b) {
            const auto ta = select_timestamp_ms(a, selection.time_field);
            const auto tb = select_timestamp_ms(b, selection.time_field);
            if (ta != tb) return query.ascending ? ta < tb : ta > tb;
            return query.ascending ? a.trade_id < b.trade_id : a.trade_id > b.trade_id;
        };

        if (query.ascending && detail::in_minute_order(selection)) {
            // MDBX orders minutes but not exact milliseconds or full IDs. Sort
            // complete minutes, never drop ties at the page boundary.
            std::vector<TradeRecord> bucket;
            std::int32_t minute = 0;
            auto skip = query.offset;
            const auto flush_bucket = [&] {
                if (skip >= bucket.size()) {
                    skip -= bucket.size();
                } else {
                    std::sort(bucket.begin(), bucket.end(), before);
                    for (auto i = skip; i < bucket.size(); ++i) {
                        rows.push_back(std::move(bucket[i]));
                        if (query.limit && rows.size() == query.limit) return false;
                    }
                    skip = 0;
                }
                bucket.clear();
                return true;
            };
            visit_selected_no_lock(selection, [&](std::uint64_t key, const TradeRecord& rec) {
                const auto next = detail::composite_key_minutes(key);
                if (next != minute && !flush_bucket()) return false;
                minute = next;
                bucket.push_back(rec);
                return true;
            });
            if (!query.limit || rows.size() < query.limit) flush_bucket();
            return result;
        }

        // Other axes and descending requests need the whole scan, but only
        // offset + limit contenders when the caller asks for a finite page.
        const auto max_size = (std::numeric_limits<std::size_t>::max)();
        const bool bounded = query.limit && query.offset <= max_size - query.limit;
        const auto keep = bounded ? query.offset + query.limit : max_size;
        visit_selected_no_lock(selection, [&](std::uint64_t, const TradeRecord& rec) {
            if (rows.size() < keep) {
                rows.push_back(rec);
                if (rows.size() == keep) std::make_heap(rows.begin(), rows.end(), before);
            } else if (before(rec, rows.front())) {
                std::pop_heap(rows.begin(), rows.end(), before);
                rows.back() = rec;
                std::push_heap(rows.begin(), rows.end(), before);
            }
            return true;
        });
        if (query.offset >= rows.size()) {
            rows.clear();
        } else {
            std::sort(rows.begin(), rows.end(), before);
            if (query.offset) rows.erase(rows.begin(), rows.begin() + query.offset);
        }
        return result;
    }

    inline TradeRecordDBStatus TradeRecordDB::erase_by_trade_id_no_lock(TradeId trade_id) {
        if (!is_open_no_lock()) return TradeRecordDBStatus::NOT_OPEN;
        if (m_read_only) return TradeRecordDBStatus::READ_ONLY;
        if (trade_id == 0) return TradeRecordDBStatus::INVALID_ARGUMENT;
        auto txn = m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
        const auto composite_opt = m_trade_id_index->find(trade_id, txn);
        if (!composite_opt) {
            txn.commit();
            return TradeRecordDBStatus::NOT_FOUND;
        }

        const auto record = m_records->find(*composite_opt, txn);
        if (!record || record->trade_id != trade_id) return TradeRecordDBStatus::DB_ERROR;
        if (record->unique_id > 0 &&
            m_uid_index->find(record->unique_id, txn) == *composite_opt) {
            m_uid_index->erase(record->unique_id, txn);
        }
        m_records->erase(*composite_opt, txn);
        m_trade_id_index->erase(trade_id, txn);
        update_last_update_no_lock(txn.handle());
        txn.commit();
        return TradeRecordDBStatus::SUCCESS;
    }

    inline TradeRecordDBStatus TradeRecordDB::clear_no_lock() {
        if (!is_open_no_lock()) return TradeRecordDBStatus::NOT_OPEN;
        if (m_read_only) return TradeRecordDBStatus::READ_ONLY;

        auto txn = m_connection->transaction(mdbxc::TransactionMode::WRITABLE);
        m_records->clear(txn);
        m_uid_index->clear(txn);
        m_trade_id_index->clear(txn);
        update_last_update_no_lock(txn.handle());
        txn.commit();
        return TradeRecordDBStatus::SUCCESS;
    }

    inline bool TradeRecordDB::resolve_broker_identity_no_lock(
        const TradeRecord& record,
        TradeId& trade_id,
        MDBX_txn* txn, WriteMode mode) const {
        const bool simulator = record.platform_type == PlatformType::SIMULATOR;
        const bool local_owner = trade_id != 0;
        // A command number can corroborate an already bound trade, not select one.
        if (simulator && record.option_hash.empty()) return local_owner;
        // Inspect every overlapping key, including crossed pairs. Neither the
        // symbol nor a contradictory second key proves a separate execution.
        return m_records->for_each_range(0, std::numeric_limits<std::uint64_t>::max(),
            [&](std::uint64_t, const TradeRecord& candidate) {
                if (!detail::overlaps_broker_key(record, candidate)) return true;
                if (simulator && candidate.option_hash.empty()) return local_owner;
                if ((trade_id != 0 && trade_id != candidate.trade_id) || !candidate.trade_id ||
                    record.account_id == 0 || record.account_id != candidate.account_id ||
                    record.platform_type == PlatformType::UNKNOWN ||
                    record.platform_type != candidate.platform_type ||
                    record.account_type == AccountType::UNKNOWN ||
                    record.account_type != candidate.account_type ||
                    (mode != WriteMode::HISTORY && detail::conflicting_correlation(record, candidate))) {
                    return false;
                }
                trade_id = candidate.trade_id;
                return true;
            }, txn);
    }

    inline bool TradeRecordDB::worker_running() const {
        std::lock_guard<std::mutex> lock(m_queue_mutex);
        return m_worker_running;
    }

    inline TradeRecordDBStatus TradeRecordDB::enqueue_command(std::function<void()> command) {
        {
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            if (!m_accepting) return TradeRecordDBStatus::QUEUE_CLOSED;
            m_work_queue.push_back(std::move(command));
        }
        m_work_cv.notify_one();
        return TradeRecordDBStatus::SUCCESS;
    }

    inline void TradeRecordDB::enqueue_callback(std::function<void()> callback) {
        std::lock_guard<std::mutex> lock(m_callback_mutex);
        m_callback_queue.push_back(std::move(callback));
    }

    inline bool TradeRecordDB::pop_command(std::function<void()>& command) {
        std::lock_guard<std::mutex> lock(m_queue_mutex);
        if (m_work_queue.empty()) return false;
        command = std::move(m_work_queue.front());
        m_work_queue.pop_front();
        ++m_active_work;
        return true;
    }

    inline void TradeRecordDB::finish_command() {
        std::lock_guard<std::mutex> lock(m_queue_mutex);
        if (m_active_work > 0) --m_active_work;
        if (m_work_queue.empty() && m_active_work == 0) {
            m_idle_cv.notify_all();
        }
    }

    inline void TradeRecordDB::execute_command(std::function<void()> command) {
        try {
            if (command) command();
        } catch (const std::exception& ex) {
            LOGIT_PRINT_ERROR("TradeRecordDB queued command error: ", ex);
        } catch (...) {
            LOGIT_PRINT_ERROR("TradeRecordDB queued command unknown error");
        }
        finish_command();
    }

    inline void TradeRecordDB::drain_work_on_caller() {
        std::function<void()> command;
        while (pop_command(command)) {
            execute_command(std::move(command));
        }
    }

    inline void TradeRecordDB::deliver_callbacks() {
        for (;;) {
            std::function<void()> callback;
            {
                std::lock_guard<std::mutex> lock(m_callback_mutex);
                if (m_callback_queue.empty()) break;
                callback = std::move(m_callback_queue.front());
                m_callback_queue.pop_front();
            }
            try {
                if (callback) callback();
            } catch (const std::exception& ex) {
                LOGIT_PRINT_ERROR("TradeRecordDB callback error: ", ex);
            } catch (...) {
                LOGIT_PRINT_ERROR("TradeRecordDB callback unknown error");
            }
        }
    }

    inline void TradeRecordDB::worker_loop() {
        for (;;) {
            std::function<void()> command;
            {
                std::unique_lock<std::mutex> lock(m_queue_mutex);
                m_work_cv.wait(lock, [this]() {
                    return m_worker_stop || !m_work_queue.empty();
                });
                if (m_worker_stop && m_work_queue.empty()) {
                    break;
                }
                command = std::move(m_work_queue.front());
                m_work_queue.pop_front();
                ++m_active_work;
            }
            execute_command(std::move(command));
        }

        std::lock_guard<std::mutex> lock(m_queue_mutex);
        m_worker_running = false;
        if (m_work_queue.empty() && m_active_work == 0) {
            m_idle_cv.notify_all();
        }
    }

} // namespace optionx::storage

#endif // OPTIONX_HEADER_STORAGES_TRADE_RECORD_DB_TRADE_RECORD_DB_IPP_INCLUDED
