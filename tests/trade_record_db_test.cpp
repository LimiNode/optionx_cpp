#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <optionx_cpp/storages.hpp>

namespace {

using optionx::TradeRecord;
using optionx::storage::TradeRecordDB;
using optionx::storage::TradeRecordDBStatus;
using optionx::storage::detail::selected_timestamp_ms;
using optionx::storage::detail::timestamp_ms_to_unix_minutes;

std::string unique_db_path(const std::string& name) {
    static std::atomic<std::uint64_t> counter{0};
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return "data/" + name + "_" + std::to_string(stamp) + "_" + std::to_string(counter.fetch_add(1));
}

mdbxc::Config make_config(const std::string& name) {
    mdbxc::Config config;
    config.pathname = unique_db_path(name);
    config.max_dbs = 4;
    config.no_subdir = false;
    config.relative_to_exe = true;
    return config;
}

TradeRecord make_record(
    std::int64_t uid,
    std::int64_t open_date,
    std::int64_t option_id = 1001,
    const std::string& option_hash = "broker-a",
    const std::string& symbol = "EURUSD") {
    TradeRecord record;
    record.unique_id = uid;
    record.unique_hash = "request-" + std::to_string(uid);
    record.account_id = 7001;
    record.option_id = option_id;
    record.option_hash = option_hash;
    record.platform_type = optionx::PlatformType::INTRADE_BAR;
    record.account_type = optionx::AccountType::DEMO;
    record.currency = optionx::CurrencyType::USD;
    record.symbol = symbol;
    record.signal_name = "mean-reversion";
    record.comment = "db-test";
    record.option_type = optionx::OptionType::CLASSIC;
    record.order_type = optionx::OrderType::BUY;
    record.amount = 15.0;
    record.refund = 0.1;
    record.min_payout = 0.75;
    record.payout = 0.82;
    record.profit = 12.3;
    record.set_open_balance(1000.0);
    record.set_close_balance(1012.3);
    record.trade_state = optionx::TradeState::IN_PROGRESS;
    record.live_state = optionx::TradeState::IN_PROGRESS;
    record.open_price = 1.12345;
    record.close_price = 1.12400;
    record.delay = 30;
    record.ping = 15;
    record.place_date = open_date;
    record.send_date = open_date;
    record.open_date = open_date;
    record.close_date = open_date + 60000;
    record.duration = 60;
    record.mm_type = optionx::MmSystemType::MARTINGALE_SIGNAL;
    record.mm_step = 2;
    record.mm_group_id = 10;
    record.mm_group_hash = "group-hash";
    record.mm_group_name = "EURUSD-demo";
    record.mm_params_json = R"({"step":2})";
    record.decision_params_json = R"({"threshold":0.6})";
    record.metadata_json = R"({"source":"test"})";
    return record;
}

bool contains_uid(const std::vector<TradeRecord>& records, std::int64_t uid) {
    return std::any_of(records.begin(), records.end(), [uid](const TradeRecord& record) {
        return record.unique_id == uid;
    });
}

} // namespace

TEST(TradeRecordDBTest, ReservesPersistentTradeIdAndAssignsRequest) {
    const auto config = make_config("trade_record_db_uid");

    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.is_open());

        EXPECT_EQ(db.get_trade_id(), 1u);

        optionx::TradeRequest request;
        ASSERT_TRUE(db.assign_trade_id(request));
        EXPECT_EQ(request.trade_id, 2u);
        EXPECT_EQ(request.unique_id, 0);

        optionx::TradeRequest legacy_request;
        ASSERT_TRUE(db.assign_trade_uid(legacy_request));
        EXPECT_EQ(legacy_request.trade_id, 3u);
        EXPECT_EQ(legacy_request.unique_id, 0);
    }

    {
        TradeRecordDB reopened(config);
        ASSERT_TRUE(reopened.is_open());
        EXPECT_EQ(reopened.get_trade_id(), 4u);
    }
}

TEST(TradeRecordDBTest, UpsertFindMigrateEraseClearAndCount) {
    const auto config = make_config("trade_record_db_direct");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const std::int64_t ts = 1712345600100;
    auto first = make_record(42, ts, 1001, "broker-a");
    auto write = db.upsert(first);
    ASSERT_TRUE(write.ok()) << write.message;
    EXPECT_EQ(write.record.trade_id, 1u);
    EXPECT_EQ(db.count(), 1u);

    const auto first_id = write.record.trade_id;
    auto by_id = db.find_by_trade_id(first_id);
    ASSERT_TRUE(by_id.ok()) << by_id.message;
    EXPECT_EQ(by_id.record.unique_id, 42);

    auto by_uid = db.find_by_uid(42);
    ASSERT_TRUE(by_uid.ok()) << by_uid.message;
    EXPECT_EQ(by_uid.record.trade_id, first_id);

    auto updated = make_record(42, ts, 1001, "broker-a");
    updated.profit = 20.5;
    auto update = db.upsert(updated);
    ASSERT_TRUE(update.ok()) << update.message;
    EXPECT_EQ(update.record.trade_id, first_id);
    EXPECT_DOUBLE_EQ(db.find_by_trade_id(first_id).record.profit, 20.5);

    auto migrated = make_record(42, ts + 1, 1001, "broker-a");
    migrated.profit = 30.0;
    auto migration = db.upsert(migrated);
    ASSERT_TRUE(migration.ok()) << migration.message;
    EXPECT_EQ(migration.record.trade_id, first_id);
    ASSERT_TRUE(db.find_by_trade_id(first_id).ok());
    ASSERT_TRUE(db.find_by_uid(42).ok());
    EXPECT_EQ(db.find_by_uid(42).record.trade_id, migration.record.trade_id);
    EXPECT_EQ(db.count(), 1u);

    auto second = make_record(43, ts + 1, 1002, "broker-b");
    auto second_write = db.upsert(second);
    ASSERT_TRUE(second_write.ok()) << second_write.message;
    EXPECT_NE(second_write.record.trade_id, migration.record.trade_id);
    EXPECT_EQ(second_write.record.trade_id, 2u);
    EXPECT_EQ(db.count(), 2u);

    auto by_timestamp = db.find_by_timestamp(ts + 1);
    ASSERT_TRUE(by_timestamp.ok()) << by_timestamp.message;
    EXPECT_EQ(by_timestamp.records.size(), 2u);
    EXPECT_TRUE(contains_uid(by_timestamp.records, 42));
    EXPECT_TRUE(contains_uid(by_timestamp.records, 43));

    auto range = db.find_range(ts, ts + 2);
    ASSERT_TRUE(range.ok()) << range.message;
    EXPECT_EQ(range.records.size(), 2u);

    EXPECT_EQ(db.erase_by_trade_id(migration.record.trade_id), TradeRecordDBStatus::SUCCESS);
    EXPECT_EQ(db.find_by_uid(42).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.count(), 1u);

    EXPECT_EQ(db.clear(), TradeRecordDBStatus::SUCCESS);
    EXPECT_EQ(db.count(), 0u);
    EXPECT_EQ(db.get_trade_id(), 3u);
}

TEST(TradeRecordDBTest, FullIdsSurviveRestartAndLowZeroIsAnOrdinarySuffix) {
    const auto config = make_config("trade_id_rollover");
    constexpr optionx::TradeId high = optionx::TradeId{1} << 32;
    auto rec = make_record(542, 1712345600100);
    rec.trade_id = high - 2;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(rec).ok());
        EXPECT_EQ(db.get_trade_id(), high - 1);
    }
    {
        TradeRecordDB db(config);
        rec.trade_id = db.get_trade_id();
        ASSERT_EQ(rec.trade_id, high);
        rec.unique_id = 543;
        ASSERT_TRUE(db.write(rec).ok());
        EXPECT_EQ(db.find_by_uid(543).record.trade_id, high);
        EXPECT_EQ(db.find_by_trade_id(high).record.unique_id, 543);
        EXPECT_EQ(db.find_by_trade_id(0).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        EXPECT_EQ(db.get_trade_id(), high + 1);
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.count(), 2u);
    EXPECT_EQ(db.find_by_trade_id(high).record.unique_id, 543);
    EXPECT_EQ(db.get_trade_id(), high + 2);
}

TEST(TradeRecordDBTest, OccupiedSuffixRejectsInsertionAndMoveAtomically) {
    const auto config = make_config("trade_id_collision");
    const auto ts = 1712345600100LL;
    auto first = make_record(400, ts, 1, "first");
    first.trade_id = 17;
    first.signal_id = 91;
    auto second = make_record(401, ts, 2, "second");
    second.trade_id = first.trade_id + (optionx::TradeId{1} << 32);
    second.signal_id = first.signal_id;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(first).ok());
        EXPECT_EQ(db.upsert(second).status, TradeRecordDBStatus::CONFLICT);
        EXPECT_EQ(db.find_by_uid(401).status, TradeRecordDBStatus::NOT_FOUND);
        EXPECT_EQ(db.find_by_trade_id(second.trade_id).status, TradeRecordDBStatus::NOT_FOUND);
        EXPECT_EQ(db.count(), 1u);
        EXPECT_EQ(db.get_trade_id(), 18u);

        second.place_date += 60000;
        ASSERT_TRUE(db.write(second).ok());
        auto moved = second;
        moved.place_date = ts;
        moved.unique_id = 402;
        EXPECT_EQ(db.write(moved).status, TradeRecordDBStatus::CONFLICT);
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.count(), 2u);
    EXPECT_EQ(db.find_by_trade_id(first.trade_id).record.unique_id, 400);
    EXPECT_EQ(db.find_by_trade_id(second.trade_id).record.place_date, ts + 60000);
    EXPECT_EQ(db.find_by_uid(400).record.trade_id, first.trade_id);
    EXPECT_EQ(db.find_by_uid(401).record.trade_id, second.trade_id);
    EXPECT_EQ(db.find_by_uid(402).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.get_trade_id(), second.trade_id + 1);
    ASSERT_EQ(db.erase_by_trade_id(second.trade_id), TradeRecordDBStatus::SUCCESS);
    ASSERT_EQ(db.clear(), TradeRecordDBStatus::SUCCESS);
    EXPECT_EQ(db.get_trade_id(), second.trade_id + 2);
}

TEST(TradeRecordDBTest, InvalidJsonImportCannotExhaustThePersistentTradeSequence) {
    const auto config = make_config("trade_id_rejected_import");
    {
        TradeRecordDB db(config);
        auto original = make_record(11, 1712345600125);
        original.trade_id = 77;
        ASSERT_TRUE(db.write(original).ok());
        nlohmann::json document = optionx::TradeRequest{};
        document["unique_id"] = 12;
        document["trade_id"] = -1;
        const auto import = [&] {
            return db.upsert(TradeRecord::from_trade(document.get<optionx::TradeRequest>()));
        };
        EXPECT_THROW(import(), nlohmann::json::exception);
        EXPECT_EQ(db.count(), 1u);
        EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
        EXPECT_FALSE(db.find_by_uid(12).found);
    }
    TradeRecordDB reopened(config);
    EXPECT_EQ(reopened.get_trade_id(), 78u);
    EXPECT_EQ(reopened.count(), 1u);
    EXPECT_FALSE(reopened.find_by_trade_id((std::numeric_limits<optionx::TradeId>::max)()).found);
}

TEST(TradeRecordDBTest, GenuineMaximumJsonIdStillExhaustsThePersistentSequence) {
    const auto config = make_config("trade_id_maximum_import");
    constexpr auto last = (std::numeric_limits<optionx::TradeId>::max)();
    {
        TradeRecordDB db(config);
        nlohmann::json document = optionx::TradeRequest{};
        document["trade_id"] = nlohmann::json::parse("18446744073709551615");
        const auto result = db.upsert(TradeRecord::from_trade(document.get<optionx::TradeRequest>()));
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.record.trade_id, last);
        EXPECT_EQ(db.get_trade_id(), 0u);
    }
    TradeRecordDB reopened(config);
    EXPECT_TRUE(reopened.find_by_trade_id(last).found);
    EXPECT_EQ(reopened.get_trade_id(), 0u);
}

TEST(TradeRecordDBTest, ExhaustionPersistsWithoutRecyclingOrSignedTruncation) {
    const auto config = make_config("trade_id_exhaustion");
    constexpr auto last = (std::numeric_limits<optionx::TradeId>::max)();
    auto record = make_record(11, 1712345600100);
    record.trade_id = last - 2;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(record).ok());
        EXPECT_EQ(db.get_trade_uid(), 0);
        EXPECT_EQ(db.get_trade_id(), last);
        EXPECT_EQ(db.get_trade_id(), 0u);
        ASSERT_EQ(db.clear(), TradeRecordDBStatus::SUCCESS);
    }
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());
    EXPECT_EQ(db.get_trade_id(), 0u);
    EXPECT_FALSE(db.upsert(TradeRecord{}).ok());
    record.trade_id = last;
    ASSERT_TRUE(db.write(record).ok());
    EXPECT_EQ(db.find_by_trade_id(last).record.unique_id, 11);
    EXPECT_EQ(db.get_trade_id(), 0u);
}

TEST(TradeRecordDBTest, FailedUpsertNeverPublishesAProvisionalId) {
    const auto config = make_config("trade_id_provisional");
    const auto ts = 1712345600125LL;
    constexpr auto high = optionx::TradeId{1} << 32;
    {
        TradeRecordDB db(config);
        auto occupied = make_record(11, ts, 0, "");
        occupied.trade_id = 1;
        ASSERT_TRUE(db.write(occupied).ok());
        occupied.trade_id = high;
        occupied.unique_id = 12;
        ASSERT_TRUE(db.write(occupied).ok());
        auto input = make_record(13, ts, 0, "");
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto failed = db.upsert(input);
            EXPECT_EQ(failed.status, TradeRecordDBStatus::CONFLICT);
            EXPECT_EQ(failed.record.trade_id, 0u);
            EXPECT_EQ(failed.record.unique_id, 13);
        }
        bool called = false;
        ASSERT_EQ(db.enqueue_upsert(input, [&](optionx::storage::TradeRecordDBWriteResult result) {
            called = true;
            EXPECT_EQ(result.status, TradeRecordDBStatus::CONFLICT);
            EXPECT_EQ(result.record.trade_id, 0u);
        }), TradeRecordDBStatus::SUCCESS);
        db.process();
        EXPECT_TRUE(called);
        input.trade_id = high + 1;
        const auto explicit_id = db.upsert(input);
        EXPECT_EQ(explicit_id.status, TradeRecordDBStatus::CONFLICT);
        EXPECT_EQ(explicit_id.record.trade_id, input.trade_id);
    }
    TradeRecordDB reopened(config);
    EXPECT_EQ(reopened.count(), 2u);
    EXPECT_EQ(reopened.find_by_uid(11).record.trade_id, 1u);
    EXPECT_EQ(reopened.find_by_uid(12).record.trade_id, high);
    EXPECT_FALSE(reopened.find_by_uid(13).found);
    EXPECT_EQ(reopened.get_trade_id(), high + 1);
}

TEST(TradeRecordDBTest, BatchCommitsNormalizedSnapshotsAndSeesOwnWrites) {
    const auto config = make_config("trade_batch_commit");
    const auto ts = 1712345600125LL;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.upsert_batch({}).ok());
        auto first = make_record(901, ts, 1, "one");
        auto updated = first;
        updated.trade_state = optionx::TradeState::WIN;
        updated.place_date += 120000;
        auto other = make_record(902, ts, 2, "two");
        const auto batch = db.upsert_batch({first, updated, other});
        ASSERT_TRUE(batch.ok()) << batch.message;
        ASSERT_EQ(batch.records.size(), 3u);
        EXPECT_EQ(batch.records[0].trade_id, 1u);
        EXPECT_EQ(batch.records[1].trade_id, 1u);
        EXPECT_EQ(batch.records[2].trade_id, 2u);
        EXPECT_EQ(first.trade_id, 0u);
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.count(), 2u);
    EXPECT_EQ(db.find_by_uid(901).record.trade_state, optionx::TradeState::WIN);
    EXPECT_EQ(db.find_by_trade_id(1).record.place_date, ts + 120000);
    EXPECT_EQ(db.find_by_uid(902).record.trade_id, 2u);
    EXPECT_EQ(db.get_trade_id(), 3u);
    db.shutdown();
    EXPECT_EQ(db.upsert_batch({}).status, TradeRecordDBStatus::NOT_OPEN);
    auto ro = config;
    ro.read_only = true;
    TradeRecordDB reader(ro);
    ASSERT_TRUE(reader.is_open());
    EXPECT_EQ(reader.upsert_batch({make_record(903, ts)}).status, TradeRecordDBStatus::READ_ONLY);
}

TEST(TradeRecordDBTest, FailedLastRowRollsBackIdsIndexesAndPriorUpdates) {
    const auto config = make_config("trade_batch_abort");
    const auto ts = 1712345600125LL;
    auto first = make_record(911, ts, 1, "one");
    first.trade_id = 17;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(first).ok());
        auto updated = first;
        updated.place_date += 60000;
        updated.unique_id = 912;
        auto next = make_record(913, ts, 2, "two");
        auto collision = make_record(914, updated.place_date, 3, "three");
        collision.trade_id = first.trade_id + (optionx::TradeId{1} << 32);
        const auto result = db.upsert_batch({updated, next, collision});
        EXPECT_EQ(result.status, TradeRecordDBStatus::CONFLICT);
        EXPECT_TRUE(result.records.empty());
        collision.unique_id = 913;
        EXPECT_EQ(db.upsert_batch({updated, next, collision}).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.count(), 1u);
    EXPECT_EQ(db.find_by_uid(911).record.place_date, ts);
    EXPECT_EQ(db.find_by_trade_id(17).record.unique_id, 911);
    EXPECT_EQ(db.find_by_trade_id(18).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.find_by_uid(912).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.find_by_uid(913).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.get_trade_id(), 18u);
}

TEST(TradeRecordDBTest, SparseBrokerMatchRollsBackEarlierBatchRows) {
    const auto config = make_config("trade_record_sparse_rollback");
    auto original = make_record(11, 1712345600125, 402, "");
    original.trade_id = 77;
    original.signal_id = 99;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(original).ok());
        auto other = make_record(13, 1712345600200, 403, "");
        auto sparse = original;
        sparse.trade_id = 0;
        sparse.unique_id = 0;
        sparse.signal_id = 0;
        sparse.order_type = optionx::OrderType::UNKNOWN;
        auto replacement = sparse;
        replacement.unique_id = 12;
        replacement.signal_id = 100;
        replacement.order_type = optionx::OrderType::SELL;
        const auto result = db.upsert_batch({other, sparse, replacement});
        EXPECT_EQ(result.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        EXPECT_TRUE(result.records.empty());
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.count(), 1u);
    EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), original.to_bytes());
    EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
    EXPECT_EQ(db.find_by_uid(12).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.find_by_uid(13).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.get_trade_id(), 78u);
}

TEST(TradeRecordDBTest, BrokerConflictOnSecondRowRollsBackFirstReservationAndIndexes) {
    const auto config = make_config("trade_batch_broker_conflict");
    auto original = make_record(11, 1712345600125, 402, "");
    original.trade_id = 77;
    original.signal_id = 99;
    original.profit = 8;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(original).ok());
        auto first = make_record(13, original.place_date, 403, "");
        first.signal_id = original.signal_id;
        auto conflict = original;
        conflict.trade_id = 0;
        conflict.unique_id = 12;
        conflict.signal_id = 100;
        conflict.order_type = optionx::OrderType::SELL;
        conflict.profit = -10;
        const auto result = db.upsert_batch({first, conflict});
        EXPECT_EQ(result.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        EXPECT_TRUE(result.records.empty());
        EXPECT_EQ(db.count(), 1u);
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), original.to_bytes());
    EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
    EXPECT_FALSE(db.find_by_uid(12).found);
    EXPECT_FALSE(db.find_by_uid(13).found);
    EXPECT_FALSE(db.find_by_trade_id(78).found);
    EXPECT_EQ(db.get_trade_id(), 78u);
}

TEST(TradeRecordDBTest, BatchSerializesConcurrentAllocations) {
    TradeRecordDB db(make_config("trade_batch_thread"));
    std::vector<std::thread> writers;
    std::atomic<int> failures{0};
    for (int i = 0; i < 4; ++i) {
        writers.emplace_back([&db, &failures, i] {
            std::vector<TradeRecord> rows(10);
            for (std::size_t j = 0; j < rows.size(); ++j) {
                rows[j].unique_id = 100 * (i + 1) + j;
                rows[j].place_date = 1712345600125LL;
            }
            const auto result = db.upsert_batch(rows);
            if (!result.ok() || result.records.size() != rows.size()) {
                ++failures;
                return;
            }
            for (std::size_t j = 0; j < rows.size(); ++j) {
                if (result.records[j].trade_id != result.records.front().trade_id + j) ++failures;
            }
        });
    }
    for (auto& thread : writers) thread.join();
    ASSERT_EQ(failures.load(), 0);
    ASSERT_EQ(db.count(), 40u);
    EXPECT_EQ(db.get_trade_id(), 41u);
}

TEST(TradeRecordDBTest, FlatPredicatesIntersectAndExclusionsTakePriority) {
    TradeRecordDB db(make_config("trade_flat_filters"));
    auto a = make_record(921, 1712345600125LL);
    a.trade_id = (optionx::TradeId{1} << 32) + 77;
    a.signal_id = 44;
    auto b = a;
    b.trade_id = 78;
    b.unique_id = 922;
    b.symbol = "GBPUSD";
    auto c = a;
    c.trade_id = 79;
    c.unique_id = 923;
    c.account_id += 1;
    ASSERT_TRUE(db.upsert_batch({a, b, c}).ok());
    optionx::TradeRecordQuery q;
    auto& f = q.selection.filter;
    f.symbols = {a.symbol, b.symbol};
    f.excluded_symbols = {b.symbol};
    f.account_types = {a.account_type};
    f.account_ids = {a.account_id};
    f.signal_names = {a.signal_name};
    f.signal_ids = {a.signal_id};
    f.platform_types = {a.platform_type};
    f.trade_currencies = {a.currency};
    auto list = db.find_records(q);
    ASSERT_TRUE(list.ok());
    ASSERT_EQ(list.records.size(), 1u);
    EXPECT_EQ(list.records[0].trade_id, a.trade_id);
    f.excluded_trade_currencies = {a.currency};
    EXPECT_TRUE(db.find_records(q).records.empty());
    f = {};
    f.trade_ids = {a.trade_id};
    f.excluded_trade_ids = {77};
    EXPECT_EQ(db.find_records(q).records.size(), 1u);
    f.excluded_signal_ids = {a.signal_id};
    EXPECT_TRUE(db.find_records(q).records.empty());
}

TEST(TradeRecordDBTest, EitherBalanceBoundRequiresAKnownCloseBalance) {
    TradeRecordDB db(make_config("trade_balance_presence"));
    TradeRecord missing;
    missing.trade_id = 1;
    missing.place_date = 1712345600125;
    missing.set_open_balance(0.0);
    auto zero = missing;
    zero.trade_id = 2;
    zero.set_close_balance(0.0);
    auto positive = zero;
    positive.trade_id = 3;
    positive.set_close_balance(10.0);
    ASSERT_TRUE(db.upsert_batch({missing, zero, positive}).ok());
    optionx::TradeRecordQuery page;
    const auto expect_ids = [&](std::vector<optionx::TradeId> ids) {
        const auto result = db.find_records(page);
        ASSERT_TRUE(result.ok()) << result.message;
        std::vector<optionx::TradeId> actual;
        for (const auto& row : result.records) actual.push_back(row.trade_id);
        EXPECT_EQ(actual, ids);
    };
    expect_ids({1, 2, 3});
    page.selection.filter.min_balance = 0;
    expect_ids({2, 3});
    page.selection.filter.max_balance = 0;
    expect_ids({2});
    page.selection.filter.min_balance.reset();
    expect_ids({2});
}

TEST(TradeRecordDBTest, LocalSelectionDefaultsAndMissingTimeAreExplicit) {
    using Mode = optionx::TimeRangeMode;
    TradeRecordDB db(make_config("trade_selection_modes"));
    auto a = make_record(931, 1712345600125LL, 1, "one");
    auto b = make_record(932, a.place_date + 1, 2, "two");
    b.close_date = 0;
    ASSERT_TRUE(db.upsert_batch({a, b}).ok());
    optionx::TradeRecordQuery q;
    EXPECT_EQ(db.find_records(q).records.size(), 2u);
    q.selection.start_ms = a.place_date;
    q.selection.stop_ms = b.place_date;
    EXPECT_EQ(db.find_records(q).records.size(), 1u);
    q.selection.range_mode = Mode::CLOSED;
    EXPECT_EQ(db.find_records(q).records.size(), 2u);
    q.selection.stop_ms = a.place_date - 1;
    EXPECT_EQ(db.find_records(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.selection.range_mode = Mode::NONE;
    EXPECT_EQ(db.find_records(q).records.size(), 2u);
    q.selection.time_field = optionx::TradeRecordTimeField::CLOSE_DATE;
    q.selection.filter.use_second_of_day = true;
    const auto has_close = db.find_records(q);
    ASSERT_EQ(has_close.records.size(), 1u);
    EXPECT_EQ(has_close.records.front().unique_id, 931);
    q.selection.filter.stop_second_of_day = 86400;
    EXPECT_EQ(db.find_records(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    q.selection = {};
    q.selection.time_field = static_cast<optionx::TradeRecordTimeField>(100);
    EXPECT_EQ(db.find_records(q).status, TradeRecordDBStatus::INVALID_ARGUMENT);
}

TEST(TradeRecordDBTest, EveryPageMatchesIndependentFullSortIncludingWideTies) {
    TradeRecordDB db(make_config("trade_sorted_pages"));
    using Field = optionx::TradeRecordTimeField;
    const auto start = 1704067200000LL;
    std::vector<TradeRecord> rows;
    for (int i = 0; i < 91; ++i) {
        auto rec = make_record(1000 + i, start + ((i * 13) % 17) * 10000);
        rec.trade_id = 100 - i + (static_cast<optionx::TradeId>(i % 3) << 32);
        rec.open_date = start + ((i * 7) % 12) * 8000;
        rec.close_date = start + ((i * 11) % 34) * 10000;
        rec.send_date = start + ((i * 5) % 13) * 13000;
        rows.push_back(rec);
    }
    ASSERT_TRUE(db.upsert_batch(rows).ok());
    for (auto field : {Field::AUTO, Field::PLACE_DATE, Field::SEND_DATE, Field::OPEN_DATE, Field::CLOSE_DATE}) {
        for (const auto asc : {true, false}) {
            SCOPED_TRACE(static_cast<int>(field));
            std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
                const auto ka = std::make_pair(select_timestamp_ms(a, field), a.trade_id);
                const auto kb = std::make_pair(select_timestamp_ms(b, field), b.trade_id);
                return asc ? ka < kb : kb < ka;
            });
            optionx::TradeRecordQuery q;
            q.selection.time_field = field;
            q.selection.start_ms = start;
            q.selection.stop_ms = start + 500000;
            q.ascending = asc;
            q.limit = 9;
            for (auto off : {0u, 3u, 31u, 88u, 91u}) {
                q.offset = off;
                const auto result = db.find_records(q);
                ASSERT_TRUE(result.ok()) << result.message;
                ASSERT_EQ(result.records.size(), (std::min)(q.limit, rows.size() - off));
                for (std::size_t i = 0; i < result.records.size(); ++i) {
                    EXPECT_EQ(result.records[i].trade_id, rows[off + i].trade_id);
                }
            }
            q.offset = (std::numeric_limits<std::size_t>::max)();
            EXPECT_TRUE(db.find_records(q).records.empty());
            q.offset = 5;
            q.limit = 0;
            EXPECT_EQ(db.find_records(q).records.size(), rows.size() - q.offset);
        }
    }
}

TEST(TradeRecordDBTest, DefaultQueryReturnsAllModernRecords) {
    const auto config = make_config("trade_record_db_default_query");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    ASSERT_TRUE(db.upsert(make_record(1, 1712345600100)).ok());

    const auto result = db.find_records(optionx::TradeRecordQuery{});
    ASSERT_TRUE(result.ok()) << result.message;
    ASSERT_EQ(result.records.size(), 1u);
    EXPECT_EQ(result.records[0].unique_id, 1);
}

TEST(TradeRecordDBTest, AllQueryReturnsAllStoredRecords) {
    const auto config = make_config("trade_record_db_all_query");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    ASSERT_TRUE(db.upsert(make_record(1, 1712345600100, 1701, "all-a")).ok());
    ASSERT_TRUE(db.upsert(make_record(2, 1712345660100, 1702, "all-b")).ok());

    const auto result = db.find_records(optionx::TradeRecordQuery::all());
    ASSERT_TRUE(result.ok()) << result.message;
    ASSERT_EQ(result.records.size(), 2u);
    EXPECT_TRUE(contains_uid(result.records, 1));
    EXPECT_TRUE(contains_uid(result.records, 2));
}

TEST(TradeRecordDBTest, WideClosedRangeDoesNotOverflowCompositeScan) {
    const auto config = make_config("trade_record_db_wide_range");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    ASSERT_TRUE(db.upsert(make_record(1, 1712345600100, 1801, "wide-a")).ok());
    ASSERT_TRUE(db.upsert(make_record(2, 1712345660100, 1802, "wide-b")).ok());

    optionx::TradeRecordQuery query;
    query.selection.range_mode = optionx::TimeRangeMode::CLOSED;
    query.selection.start_ms = 0;
    query.selection.stop_ms = std::numeric_limits<std::int64_t>::max();

    const auto queried = db.find_records(query);
    ASSERT_TRUE(queried.ok()) << queried.message;
    ASSERT_EQ(queried.records.size(), 2u);
    EXPECT_TRUE(contains_uid(queried.records, 1));
    EXPECT_TRUE(contains_uid(queried.records, 2));

    const auto ranged = db.find_range(0, std::numeric_limits<std::int64_t>::max());
    ASSERT_TRUE(ranged.ok()) << ranged.message;
    ASSERT_EQ(ranged.records.size(), 2u);
    EXPECT_TRUE(contains_uid(ranged.records, 1));
    EXPECT_TRUE(contains_uid(ranged.records, 2));
}

TEST(TradeRecordDBTest, WriteRemovesStaleUidIndexWhenUidChanges) {
    const auto config = make_config("trade_record_db_stale_uid");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    auto original = make_record(50, 1712345600125, 1501, "stale-uid");
    original.trade_id = 10;
    ASSERT_TRUE(db.write(original).ok());

    auto updated = make_record(51, 1712345600125, 1501, "stale-uid");
    updated.trade_id = 10;
    ASSERT_TRUE(db.write(updated).ok());

    EXPECT_EQ(db.find_by_uid(50).status, TradeRecordDBStatus::NOT_FOUND);
    ASSERT_TRUE(db.find_by_uid(51).ok());
    EXPECT_EQ(db.find_by_uid(51).record.trade_id, 10u);
}

TEST(TradeRecordDBTest, ReusingOldUidAfterSameMinuteReplacementDoesNotOverwriteTrade) {
    for (bool use_write : {true, false}) {
        SCOPED_TRACE(use_write);
        const auto config = make_config("trade_record_db_reuse_uid");
        const auto ts = 1712345600125LL;
        {
            TradeRecordDB db(config);
            auto rec = make_record(50, ts, 1501, "original");
            rec.trade_id = 10;
            ASSERT_TRUE(db.write(rec).ok());
            rec.unique_id = 51;
            rec.place_date += 1;
            ASSERT_TRUE((use_write ? db.write(rec) : db.upsert(rec)).ok());
        }

        TradeRecordDB db(config);
        const auto next = db.upsert(make_record(50, ts, 1502, "another"));
        ASSERT_TRUE(next.ok()) << next.message;
        EXPECT_NE(next.record.trade_id, 10u);
        EXPECT_EQ(db.find_by_trade_id(10).record.unique_id, 51);
        EXPECT_EQ(db.find_by_uid(51).record.trade_id, 10u);
        EXPECT_EQ(db.find_by_uid(50).record.trade_id, next.record.trade_id);
        EXPECT_EQ(db.count(), 2u);
    }
}

TEST(TradeRecordDBTest, ExistingStaleUidIndexCannotSelectAnUnrelatedSnapshot) {
    const auto config = make_config("trade_record_db_legacy_uid");
    const auto ts = 1712345600125LL;
    {
        TradeRecordDB db(config);
        auto original = make_record(51, ts);
        original.trade_id = 10;
        ASSERT_TRUE(db.write(original).ok());
    }
    {
        auto connection = mdbxc::Connection::create(config);
        mdbxc::KeyValueTable<std::int64_t, std::uint64_t> index(connection, "trade_record_uid_index");
        const auto key = index.find(51);
        ASSERT_TRUE(key);
        index.insert_or_assign(50, *key);
    }
    TradeRecordDB db(config);
    const auto result = db.upsert(make_record(50, ts, 0, ""));
    ASSERT_TRUE(result.ok()) << result.message;
    EXPECT_NE(result.record.trade_id, 10u);
    EXPECT_EQ(db.find_by_uid(51).record.trade_id, 10u);
    EXPECT_EQ(db.count(), 2u);
}

TEST(TradeRecordDBTest, CorrelationConflictCannotReplaceAnotherLegOfSameSignal) {
    TradeRecordDB db(make_config("trade_record_db_signal_legs"));
    auto first = make_record(12, 1712345600125, 401, "first");
    first.signal_id = 99;
    first.trade_id = 10;
    ASSERT_TRUE(db.write(first).ok());
    auto second = make_record(12, first.place_date, 402, "second");
    second.signal_id = first.signal_id;
    EXPECT_EQ(db.upsert(second).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_EQ(db.find_by_trade_id(10).record.option_id, 401);

    second.trade_id = 11;
    EXPECT_EQ(db.write(second).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_EQ(db.upsert(second).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_EQ(db.find_by_uid(12).record.trade_id, 10u);
    EXPECT_EQ(db.count(), 1u);
    second.unique_id = 13;
    ASSERT_TRUE(db.upsert(second).ok());
    optionx::TradeRecordQuery query;
    query.selection.filter.signal_ids = {99};
    const auto both = db.find_records(query);
    ASSERT_TRUE(both.ok());
    ASSERT_EQ(both.records.size(), 2u);
    EXPECT_EQ(both.records[0].trade_id, 10u);
    EXPECT_EQ(both.records[1].trade_id, 11u);
}

TEST(TradeRecordDBTest, BrokerFallbackRejectsContradictoryEvidenceBeforeWriting) {
    const auto config = make_config("trade_record_db_broker_conflict");
    auto original = make_record(11, 1712345600125, 402, "");
    original.trade_id = 77;
    original.signal_id = 99;
    original.trade_state = optionx::TradeState::WIN;
    original.profit = 8;
    const auto verify = [&](TradeRecordDB& db) {
        EXPECT_EQ(db.count(), 1u);
        EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), original.to_bytes());
        EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
        EXPECT_EQ(db.find_by_uid(12).status, TradeRecordDBStatus::NOT_FOUND);
    };
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(original).ok());
        auto incoming = original;
        incoming.trade_id = 0;
        incoming.unique_id = 0; // Force broker lookup even for the signal-only conflict.
        incoming.profit = -10;
        incoming.trade_state = optionx::TradeState::LOSS;
        auto other = incoming;
        other.unique_id = 12;
        EXPECT_EQ(db.upsert(other).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        verify(db);
        other = incoming;
        other.signal_id = 100;
        EXPECT_EQ(db.upsert(other).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        verify(db);
        other = incoming;
        other.order_type = optionx::OrderType::SELL;
        EXPECT_EQ(db.upsert(other).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        verify(db);
        other = incoming;
        other.unique_hash = "different-request";
        EXPECT_EQ(db.upsert(other).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        verify(db);

        incoming.unique_id = 12;
        incoming.signal_id = 100;
        incoming.order_type = optionx::OrderType::SELL;
        bool called = false;
        ASSERT_EQ(db.enqueue_upsert(incoming, [&](optionx::storage::TradeRecordDBWriteResult result) {
            called = true;
            EXPECT_EQ(result.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        }), TradeRecordDBStatus::SUCCESS);
        EXPECT_FALSE(called);
        db.process();
        EXPECT_TRUE(called);
        verify(db);
    }
    TradeRecordDB reopened(config);
    verify(reopened);
    EXPECT_EQ(reopened.get_trade_id(), 78u);
}

TEST(TradeRecordDBTest, ImplicitUpdateCannotEraseEvidenceBeforeASecondMatch) {
    const auto config = make_config("trade_record_identity_sequence");
    auto original = make_record(11, 1712345600125, 402);
    original.trade_id = 77;
    original.signal_id = 99;
    auto incoming = original;
    incoming.trade_id = 0;
    const auto retained = [&](TradeRecordDB& db) {
        EXPECT_EQ(db.count(), 1u);
        EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), original.to_bytes());
        EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
        EXPECT_EQ(db.find_by_uid(12).status, TradeRecordDBStatus::NOT_FOUND);
    };
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(original).ok());
        const auto reject_missing = [&](auto field) {
            auto sparse = incoming;
            sparse.*field = {};
            EXPECT_EQ(db.upsert(sparse).status, TradeRecordDBStatus::INVALID_ARGUMENT);
            retained(db);
        };
        reject_missing(&TradeRecord::unique_id); // broker lookup
        reject_missing(&TradeRecord::signal_id); // UID lookup
        reject_missing(&TradeRecord::order_type);
        reject_missing(&TradeRecord::unique_hash);
        reject_missing(&TradeRecord::option_id);
        reject_missing(&TradeRecord::option_hash);
        reject_missing(&TradeRecord::account_id);
        reject_missing(&TradeRecord::platform_type);
        reject_missing(&TradeRecord::account_type);
        reject_missing(&TradeRecord::symbol);
        reject_missing(&TradeRecord::currency);
        reject_missing(&TradeRecord::option_type);
        auto sparse = incoming;
        sparse.unique_id = 0;
        sparse.signal_id = 0;
        sparse.order_type = optionx::OrderType::UNKNOWN;
        EXPECT_EQ(db.upsert(sparse).status, TradeRecordDBStatus::INVALID_ARGUMENT);
        retained(db);
    }
    TradeRecordDB db(config);
    retained(db);
    auto contradictory = incoming;
    contradictory.unique_id = 12;
    contradictory.signal_id = 100;
    contradictory.order_type = optionx::OrderType::SELL;
    EXPECT_EQ(db.upsert(contradictory).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    retained(db);
    EXPECT_EQ(db.get_trade_id(), 78u);
}

TEST(TradeRecordDBTest, QueuedSparseUpdateReportsRejectionAfterAdmission) {
    const auto config = make_config("trade_record_sparse_queue");
    auto original = make_record(11, 1712345600125, 402);
    original.trade_id = 77;
    original.signal_id = 99;
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(original).ok());
        auto sparse = original;
        sparse.trade_id = 0;
        sparse.signal_id = 0;
        auto replacement = sparse;
        replacement.signal_id = 100;
        unsigned callbacks = 0;
        const auto rejected = [&](optionx::storage::TradeRecordDBWriteResult result) {
            ++callbacks;
            EXPECT_EQ(result.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        };
        ASSERT_EQ(db.enqueue_upsert(sparse, rejected), TradeRecordDBStatus::SUCCESS);
        ASSERT_EQ(db.enqueue_upsert(replacement, rejected), TradeRecordDBStatus::SUCCESS);
        EXPECT_EQ(callbacks, 0u);
        db.process();
        EXPECT_EQ(callbacks, 2u);
    }
    TradeRecordDB reopened(config);
    EXPECT_EQ(reopened.count(), 1u);
    EXPECT_EQ(reopened.find_by_uid(11).record.to_bytes(), original.to_bytes());
    EXPECT_EQ(reopened.get_trade_id(), 78u);
}

TEST(TradeRecordDBTest, ImplicitEnrichmentAndExplicitReplacementRemainAvailable) {
    TradeRecordDB db(make_config("trade_record_identity_controls"));
    auto original = make_record(0, 1712345600125, 402, "");
    original.trade_id = 77;
    original.unique_hash.clear();
    original.order_type = optionx::OrderType::UNKNOWN;
    ASSERT_TRUE(db.write(original).ok());
    auto known = make_record(11, 1712345600125, 402, "");
    known.signal_id = 99;
    ASSERT_TRUE(db.upsert(known).ok());
    ASSERT_EQ(db.find_by_uid(11).record.trade_id, 77u);
    known.profit = 18.0;
    ASSERT_TRUE(db.upsert(known).ok());
    EXPECT_DOUBLE_EQ(db.find_by_trade_id(77).record.profit, 18.0);
    ASSERT_TRUE(db.upsert(original).ok()); // explicit ID authorizes replacement
    EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), original.to_bytes());
    EXPECT_EQ(db.find_by_uid(11).status, TradeRecordDBStatus::NOT_FOUND);
    EXPECT_EQ(db.count(), 1u);
}

TEST(TradeRecordDBTest, AmbiguousBrokerMatchDoesNotSelectFirstAccount) {
    TradeRecordDB db(make_config("trade_record_db_ambiguous"));
    auto rec = make_record(0, 1712345600125);
    rec.trade_id = 10;
    ASSERT_TRUE(db.write(rec).ok());
    rec.account_id = 7002;
    rec.trade_id = 11;
    ASSERT_TRUE(db.write(rec).ok());
    rec.account_id = 0;
    rec.trade_id = 0;
    EXPECT_EQ(db.upsert(rec).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_EQ(db.find_by_trade_id(10).record.account_id, 7001);
    EXPECT_EQ(db.find_by_trade_id(11).record.account_id, 7002);
    rec.account_id = 7002;
    const auto matched = db.upsert(rec);
    ASSERT_TRUE(matched.ok()) << matched.message;
    EXPECT_EQ(matched.record.trade_id, 11u);
    EXPECT_EQ(db.count(), 2u);
}

TEST(TradeRecordDBTest, CrossedBrokerKeysNeverAllocateOrPublishAnExtraLeg) {
    const auto config = make_config("trade_crossed");
    auto a = make_record(11, 1712345600125, 402, "A");
    a.trade_id = 77;
    a.signal_id = 42;
    a.trade_state = optionx::TradeState::WIN;
    a.profit = 8;
    auto b = a;
    b.trade_id = 78;
    b.unique_id = 12;
    b.option_id = 403;
    b.option_hash = "B";
    auto incoming = a;
    incoming.trade_id = 0;
    incoming.unique_id = 0;
    incoming.option_hash = "B";
    const auto verify = [&](TradeRecordDB& db) {
        EXPECT_EQ(db.count(), 2u);
        EXPECT_EQ(db.find_by_trade_id(77).record.to_bytes(), a.to_bytes());
        EXPECT_EQ(db.find_by_trade_id(78).record.to_bytes(), b.to_bytes());
        EXPECT_EQ(db.find_by_uid(11).record.trade_id, 77u);
        EXPECT_EQ(db.find_by_uid(12).record.trade_id, 78u);
        EXPECT_FALSE(db.find_by_uid(13).found);
        EXPECT_FALSE(db.find_by_trade_id(79).found);
        optionx::TradeStatsQuery q;
        q.metrics = {optionx::TradeMetric::PROFIT};
        const auto stats = db.get_stats(q);
        ASSERT_TRUE(stats.ok());
        EXPECT_DOUBLE_EQ(stats.stats.total_profit, 16);
    };
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.upsert_batch({a, b}).ok());
        for (auto bad : {incoming, make_record(0, a.open_date, 402, "C"),
                         make_record(0, a.open_date, 404, "A"),
                         make_record(0, a.open_date, 402, "A", "GBPUSD")}) {
            const auto result = db.upsert(bad);
            EXPECT_EQ(result.status, TradeRecordDBStatus::INVALID_ARGUMENT);
            EXPECT_EQ(result.record.trade_id, 0u);
        }
        bool rejected = false;
        ASSERT_EQ(db.enqueue_upsert(incoming, [&](const auto& result) {
            rejected = result.status == TradeRecordDBStatus::INVALID_ARGUMENT &&
                       result.record.trade_id == 0;
        }), TradeRecordDBStatus::SUCCESS);
        db.process();
        EXPECT_TRUE(rejected);
        const auto batch = db.upsert_batch({make_record(13, a.open_date, 405, "D"), incoming});
        EXPECT_EQ(batch.status, TradeRecordDBStatus::INVALID_ARGUMENT);
        EXPECT_TRUE(batch.records.empty());
        verify(db);
    }
    TradeRecordDB reopened(config);
    verify(reopened);
    EXPECT_EQ(reopened.get_trade_id(), 79u);
}

TEST(TradeRecordDBTest, BrokerKeysAreScopedAndSimulatorCommandsAreRunLocal) {
    TradeRecordDB db(make_config("trade_scoped_keys"));
    auto rec = make_record(0, 1712345600125, 402, "A");
    auto other = rec;
    other.account_type = optionx::AccountType::REAL;
    auto third = rec;
    third.account_id++;
    third.option_hash = "B";
    ASSERT_TRUE(db.upsert_batch({rec, other, third}).ok());
    EXPECT_EQ(db.count(), 3u);
    rec.platform_type = optionx::PlatformType::SIMULATOR;
    rec.option_hash = "optionx.sim/v1:1:a:7001:1:x:402";
    const auto first = db.upsert(rec);
    ASSERT_TRUE(first.ok());
    rec.option_hash = "optionx.sim/v1:1:a:7001:1:y:402";
    const auto second = db.upsert(rec);
    ASSERT_TRUE(second.ok());
    EXPECT_NE(first.record.trade_id, second.record.trade_id);
    EXPECT_EQ(db.upsert(rec).record.trade_id, second.record.trade_id);
    rec.option_id++;
    EXPECT_EQ(db.upsert(rec).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    rec.option_hash.clear();
    EXPECT_EQ(db.upsert(rec).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    rec.option_id = 0;
    rec.signal_id = 42;
    ASSERT_TRUE(db.upsert_batch({rec, rec}).ok());
    EXPECT_EQ(db.count(), 7u);
}

TEST(TradeRecordDBTest, SimulatorHistoryDoesNotUseCommandNumbersToOverrideLocalOwners) {
    TradeRecordDB db(make_config("trade_sim_history"));
    auto legacy = make_record(11, 1712345600125, 402, "");
    legacy.platform_type = optionx::PlatformType::SIMULATOR;
    legacy.trade_id = 77;
    auto other = legacy;
    other.unique_id = 12;
    other.trade_id = 78;
    other.option_hash = "optionx.sim/v1:1:a:7001:1:y:402";
    ASSERT_TRUE(db.upsert_batch({legacy, other}).ok());

    TradeRecord row;
    row.platform_type = legacy.platform_type;
    row.account_type = legacy.account_type;
    row.account_id = legacy.account_id;
    row.option_id = 402;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    row.trade_id = other.trade_id;
    EXPECT_EQ(db.reconcile_history(row).record.option_hash, other.option_hash);
    row.unique_id = legacy.unique_id;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    row.trade_id = 0;
    row.option_hash = "optionx.sim/v1:1:a:7001:1:x:402";
    const auto enriched = db.reconcile_history(row);
    ASSERT_TRUE(enriched.ok()) << enriched.message;
    EXPECT_EQ(enriched.record.trade_id, legacy.trade_id);
    row.unique_id = 0;
    EXPECT_EQ(db.reconcile_history(row).record.trade_id, legacy.trade_id);
    row.option_hash = other.option_hash;
    EXPECT_EQ(db.reconcile_history(row).record.trade_id, other.trade_id);
    row.trade_id = legacy.trade_id;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    EXPECT_EQ(db.count(), 2u);
    EXPECT_EQ(db.get_trade_id(), 79u);
}

TEST(TradeRecordDBTest, ReconcileHistoryPreservesLocalFactsAndSettlesOnce) {
    const auto config = make_config("trade_history_import");
    auto local = make_record(11, 1712345600125, 402, "A");
    local.trade_id = (optionx::TradeId{1} << 53) + 77;
    local.signal_id = 42;
    local.bridge_id = 3;
    local.user_data = "local";
    local.set_last_in_group(true);
    auto settled = local;
    settled.trade_state = settled.live_state = optionx::TradeState::STANDOFF;
    settled.profit = 0;
    settled.close_price = settled.open_price;
    settled.set_close_balance(0);

    TradeRecord row;
    row.platform_type = local.platform_type;
    row.account_id = local.account_id;
    row.account_type = local.account_type;
    row.option_id = local.option_id;
    row.trade_state = row.live_state = settled.trade_state;
    row.close_price = settled.close_price;
    row.set_close_balance(0);
    {
        TradeRecordDB db(config);
        ASSERT_TRUE(db.write(local).ok());
        EXPECT_FALSE(db.upsert(row).ok()); // Full snapshots still require evidence.
        const auto imported = db.reconcile_history(row);
        ASSERT_TRUE(imported.ok()) << imported.message;
        EXPECT_EQ(imported.record.to_bytes(), settled.to_bytes());
    }
    TradeRecordDB db(config);
    EXPECT_EQ(db.reconcile_history(row).record.to_bytes(), settled.to_bytes());
    row.option_hash = "B";
    EXPECT_FALSE(db.reconcile_history(row).ok());
    row.option_hash.clear();
    row.trade_state = optionx::TradeState::IN_PROGRESS;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    row.trade_state = optionx::TradeState::LOSS;
    row.profit = -15;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    EXPECT_EQ(db.find_by_uid(11).record.to_bytes(), settled.to_bytes());
    EXPECT_EQ(db.count(), 1u);
    EXPECT_EQ(db.get_trade_id(), local.trade_id + 1);
}

TEST(TradeRecordDBTest, ReconcileByStringOrLocalKeyAndRejectUnprovenLegs) {
    TradeRecordDB db(make_config("trade_history_keys"));
    auto leg = make_record(11, 1712345600125, 0, "");
    leg.signal_id = 42;
    leg.trade_id = 77;
    auto sibling = leg;
    sibling.trade_id++;
    sibling.unique_id++;
    ASSERT_TRUE(db.upsert_batch({leg, sibling}).ok());
    TradeRecord row;
    row.platform_type = leg.platform_type;
    row.account_type = leg.account_type;
    row.account_id = leg.account_id;
    row.signal_id = leg.signal_id;
    row.open_date = leg.open_date;
    row.amount = leg.amount;
    row.symbol = leg.symbol;
    row.order_type = leg.order_type;
    row.unique_hash = leg.unique_hash;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    auto q = optionx::TradeRecordQuery::all();
    q.selection.time_field = optionx::TradeRecordTimeField::OPEN_DATE;
    q.selection.start_ms = row.open_date;
    q.selection.stop_ms = row.open_date + 1;
    auto& f = q.selection.filter;
    f.account_ids = {row.account_id};
    f.symbols = {row.symbol};
    f.order_types = {row.order_type};
    f.min_amount = f.max_amount = row.amount;
    EXPECT_EQ(db.find_records(q).records.size(), 2u);
    row.unique_id = leg.unique_id;
    row.option_hash = "string-key";
    EXPECT_EQ(db.reconcile_history(row).record.trade_id, 77u);
    row.unique_id = 0;
    row.unique_hash.clear();
    row.signal_id = 0;
    EXPECT_EQ(db.reconcile_history(row).record.unique_id, 11);
    row.trade_id = sibling.trade_id;
    EXPECT_FALSE(db.reconcile_history(row).ok()); // Key already attached to the other leg.
    row.option_hash.clear();
    ++row.account_id;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    --row.account_id;
    row.close_price = 1.25;
    EXPECT_EQ(db.reconcile_history(row).record.unique_id, 12);
    EXPECT_EQ(db.find_by_trade_id(78).record.close_price, 1.25);
    row.trade_id = 0;
    row.option_hash = "independent";
    row.account_type = optionx::AccountType::UNKNOWN;
    EXPECT_FALSE(db.reconcile_history(row).ok());
    row.account_type = leg.account_type;
    ASSERT_EQ(db.reconcile_history(row).record.trade_id, 79u);
    EXPECT_EQ(db.reconcile_history(row).record.trade_id, 79u);
    EXPECT_EQ(db.count(), 3u);
    EXPECT_EQ(db.get_trade_id(), 80u);
}

TEST(TradeRecordDBTest, TwoScopedBrokerMatchesRequireExplicitPhysicalId) {
    TradeRecordDB db(make_config("trade_record_db_duplicate_broker"));
    auto rec = make_record(0, 1712345600125);
    rec.trade_id = 10;
    ASSERT_TRUE(db.write(rec).ok());
    rec.trade_id = 11;
    ASSERT_TRUE(db.write(rec).ok());
    rec.trade_id = 0;
    EXPECT_EQ(db.upsert(rec).status, TradeRecordDBStatus::INVALID_ARGUMENT);
    EXPECT_EQ(db.count(), 2u);
}

TEST(TradeRecordDBTest, ZeroRangeAndAbsentPlaceDateRespectTheSelectedField) {
    TradeRecordDB db(make_config("trade_record_db_absent_place"));
    auto rec = make_record(0, 1712345600125);
    rec.trade_id = 1;
    rec.place_date = 0;
    ASSERT_TRUE(db.write(rec).ok());
    rec.trade_id = 2;
    rec.place_date = rec.open_date;
    ASSERT_TRUE(db.write(rec).ok());
    auto query = optionx::TradeRecordQuery::all();
    query.selection.time_field = optionx::TradeRecordTimeField::PLACE_DATE;
    query.selection.range_mode = optionx::TimeRangeMode::CLOSED;
    const auto exact = db.find_records(query);
    ASSERT_TRUE(exact.ok());
    ASSERT_EQ(exact.records.size(), 1u);
    EXPECT_EQ(exact.records.front().trade_id, 1u);
    query.selection.range_mode = optionx::TimeRangeMode::HALF_OPEN;
    EXPECT_TRUE(db.find_records(query).records.empty());
}

TEST(TradeRecordDBTest, NonIndexedTimesAreExactAcrossDaysAndRangeBoundaries) {
    TradeRecordDB db(make_config("trade_record_db_far_dates"));
    const auto target = 1712345600125LL;
    for (int delta : {-1, 0, 1}) {
        auto rec = make_record(0, target - 3 * 86400000LL);
        rec.trade_id = 10 + delta;
        rec.send_date = rec.open_date = rec.close_date = target + delta;
        ASSERT_TRUE(db.write(rec).ok());
    }
    using Field = optionx::TradeRecordTimeField;
    for (auto field : {Field::SEND_DATE, Field::OPEN_DATE, Field::CLOSE_DATE}) {
        SCOPED_TRACE(static_cast<int>(field));
        optionx::TradeRecordQuery query;
        query.selection.time_field = field;
        query.selection.range_mode = optionx::TimeRangeMode::HALF_OPEN;
        query.selection.start_ms = target;
        query.selection.stop_ms = target + 1;
        const auto result = db.find_records(query);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.records.size(), 1u);
        if (result.records.size() != 1) continue;
        EXPECT_EQ(result.records.front().trade_id, 10u);

        query.selection.range_mode = optionx::TimeRangeMode::CLOSED;
        query.ascending = false;
        query.offset = 1;
        query.limit = 1;
        const auto page = db.find_records(query);
        ASSERT_TRUE(page.ok());
        ASSERT_EQ(page.records.size(), 1u);
        EXPECT_EQ(page.records.front().trade_id, 10u);
    }
}

TEST(TradeRecordDBTest, ExplicitClassicCloseControlsTheProjectedStateFilter) {
    TradeRecordDB db(make_config("trade_classic_expiry"));
    auto pending = make_record(11, 1712345600125, 401, "");
    pending.close_date = pending.open_date + 600000;
    auto anchor = make_record(12, pending.open_date + 60000, 402, "");
    anchor.trade_state = optionx::TradeState::WIN;
    ASSERT_TRUE(db.upsert_batch({pending, anchor}).ok());
    optionx::TradeRecordQuery query;
    query.selection.fix_stale_status = true;
    query.selection.wait_status_sec = 30;
    query.selection.filter.trade_states = {optionx::TradeState::IN_PROGRESS};
    const auto result = db.find_records(query);
    ASSERT_TRUE(result.ok()) << result.message;
    ASSERT_EQ(result.records.size(), 1u);
    EXPECT_EQ(result.records.front().unique_id, 11);
    EXPECT_EQ(db.find_by_uid(11).record.trade_state, optionx::TradeState::IN_PROGRESS);
}

TEST(TradeRecordDBTest, ProjectedStaleStatusObeysStatePredicatesBeforePaging) {
    using State = optionx::TradeState;
    TradeRecordDB db(make_config("trade_record_db_project_status"));
    auto pending = make_record(0, 1712345600125);
    pending.trade_id = 10;
    ASSERT_TRUE(db.write(pending).ok());
    auto resolved = make_record(0, pending.place_date + 180000);
    resolved.trade_id = 11;
    resolved.trade_state = State::WIN;
    ASSERT_TRUE(db.write(resolved).ok());

    optionx::TradeRecordQuery query;
    const auto raw = db.find_records(query);
    ASSERT_EQ(raw.records.size(), 2u);
    EXPECT_EQ(raw.records.front().trade_state, State::IN_PROGRESS);
    query.selection.fix_stale_status = true;
    query.selection.filter.excluded_trade_states = {State::CHECK_ERROR};
    query.limit = 1;
    auto list = db.find_records(query);
    ASSERT_TRUE(list.ok());
    ASSERT_EQ(list.records.size(), 1u);
    EXPECT_EQ(list.records.front().trade_id, 11u);
    query.selection.filter = {};
    query.selection.filter.trade_states = {State::CHECK_ERROR};
    list = db.find_records(query);
    ASSERT_TRUE(list.ok());
    ASSERT_EQ(list.records.size(), 1u);
    EXPECT_EQ(list.records.front().trade_id, 10u);
    EXPECT_EQ(list.records.front().trade_state, State::CHECK_ERROR);
    query.selection.fix_stale_status = false;
    EXPECT_TRUE(db.find_records(query).records.empty());
    EXPECT_EQ(db.find_by_trade_id(10).record.trade_state, State::IN_PROGRESS);
}

TEST(TradeRecordDBTest, EmptySelectionAndClosedDatabaseHaveDifferentStatuses) {
    TradeRecordDB db(make_config("trade_record_db_result_status"));
    const auto empty = db.find_records({});
    ASSERT_TRUE(empty.ok());
    EXPECT_TRUE(empty.records.empty());
    db.shutdown();
    EXPECT_EQ(db.find_records({}).status, TradeRecordDBStatus::NOT_OPEN);
    EXPECT_TRUE(db.find_records_vector({}).empty()); // Compatibility method drops the status.
}

TEST(TradeRecordDBTest, WriteBumpsNextTradeIdPastManualTradeId) {
    const auto config = make_config("trade_record_db_manual_id");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    auto manual = make_record(0, 1712345600130, 1601, "manual-id");
    manual.trade_id = 25;
    ASSERT_TRUE(db.write(manual).ok());

    EXPECT_EQ(db.get_trade_id(), 26u);
}

TEST(TradeRecordDBTest, UpsertAllocatesLinearIdWithoutTimestamp) {
    const auto config = make_config("trade_record_db_no_timestamp");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    TradeRecord record;
    record.symbol = "EURUSD";
    record.amount = 10.0;

    auto write = db.upsert(record);
    ASSERT_TRUE(write.ok()) << write.message;
    EXPECT_EQ(write.record.trade_id, 1u);
    EXPECT_TRUE(db.find_by_trade_id(write.record.trade_id).ok());
}

TEST(TradeRecordDBTest, SameMillisecondTradesGetDifferentLinearIds) {
    const auto config = make_config("trade_record_db_same_ms");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const std::int64_t ts = 1712345600150;
    auto first = db.upsert(make_record(1, ts, 2001, "same-ms-a"));
    auto second = db.upsert(make_record(2, ts, 2002, "same-ms-b"));

    ASSERT_TRUE(first.ok()) << first.message;
    ASSERT_TRUE(second.ok()) << second.message;
    EXPECT_NE(first.record.trade_id, second.record.trade_id);

    auto by_timestamp = db.find_by_timestamp(ts);
    ASSERT_TRUE(by_timestamp.ok()) << by_timestamp.message;
    EXPECT_EQ(by_timestamp.records.size(), 2u);
}

TEST(TradeRecordDBTest, BrokerIdentityUpdatesExistingTimestampRecord) {
    const auto config = make_config("trade_record_db_identity");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const std::int64_t ts = 1712345600200;
    auto initial = make_record(0, ts, 5001, "identity-hash");
    initial.unique_hash.clear(); // No correlation evidence until the update.
    auto original = db.upsert(initial);
    ASSERT_TRUE(original.ok()) << original.message;

    auto same_broker = make_record(77, ts, 5001, "identity-hash");
    same_broker.profit = -15.0;
    auto update = db.upsert(same_broker);
    ASSERT_TRUE(update.ok()) << update.message;
    EXPECT_EQ(update.record.trade_id, original.record.trade_id);
    EXPECT_EQ(db.count(), 1u);
    EXPECT_EQ(db.find_by_uid(77).record.trade_id, original.record.trade_id);
    EXPECT_DOUBLE_EQ(db.find_by_trade_id(original.record.trade_id).record.profit, -15.0);
}

TEST(TradeRecordDBTest, ProcessRunsQueuedWorkOnCallerThread) {
    const auto config = make_config("trade_record_db_process");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const auto caller_thread = std::this_thread::get_id();
    bool upsert_called = false;
    std::thread::id callback_thread;

    EXPECT_EQ(
        db.enqueue_upsert(make_record(10, 1712345600300), [&](optionx::storage::TradeRecordDBWriteResult result) {
            upsert_called = true;
            callback_thread = std::this_thread::get_id();
            EXPECT_TRUE(result.ok()) << result.message;
        }),
        TradeRecordDBStatus::SUCCESS);

    EXPECT_FALSE(upsert_called);
    db.process();
    EXPECT_TRUE(upsert_called);
    EXPECT_EQ(callback_thread, caller_thread);

    bool read_called = false;
    EXPECT_EQ(
        db.enqueue_find_by_uid(10, [&](optionx::storage::TradeRecordDBReadResult result) {
            read_called = true;
            EXPECT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(std::this_thread::get_id(), caller_thread);
        }),
        TradeRecordDBStatus::SUCCESS);

    db.process();
    EXPECT_TRUE(read_called);
}

TEST(TradeRecordDBTest, WorkerFlushDeliversCallbacksOnFlushThread) {
    const auto config = make_config("trade_record_db_worker");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());
    ASSERT_TRUE(db.run());

    const auto caller_thread = std::this_thread::get_id();
    bool callback_called = false;
    std::thread::id callback_thread;

    EXPECT_EQ(
        db.enqueue_upsert(make_record(11, 1712345600400), [&](optionx::storage::TradeRecordDBWriteResult result) {
            callback_called = true;
            callback_thread = std::this_thread::get_id();
            EXPECT_TRUE(result.ok()) << result.message;
        }),
        TradeRecordDBStatus::SUCCESS);

    db.flush();
    EXPECT_TRUE(callback_called);
    EXPECT_EQ(callback_thread, caller_thread);
    EXPECT_TRUE(db.find_by_uid(11).ok());
}

TEST(TradeRecordDBTest, ShutdownRejectsQueuedWork) {
    const auto config = make_config("trade_record_db_shutdown");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    db.shutdown();
    EXPECT_EQ(db.enqueue_upsert(make_record(12, 1712345600500)), TradeRecordDBStatus::QUEUE_CLOSED);
    EXPECT_EQ(db.find_by_uid(12).status, TradeRecordDBStatus::NOT_OPEN);
}

TEST(SpreadPackTest, PacksAndUnpacksValues) {
    optionx::SpreadPack pack;
    pack.set_open_spread(0.00015, 5);
    pack.set_close_spread(-0.00010, 5);

    EXPECT_DOUBLE_EQ(pack.open_spread(), 0.00015);
    EXPECT_DOUBLE_EQ(pack.close_spread(), -0.00010);
    EXPECT_DOUBLE_EQ(pack.spread_difference(), -0.00025);
    EXPECT_TRUE(pack.is_open_spread_positive());
    EXPECT_FALSE(pack.is_close_spread_positive());
}

TEST(SpreadPackTest, PreservesCloseSpreadWhenOpenIsSetAfterwards) {
    optionx::SpreadPack pack;
    pack.set_close_spread(-0.00010, 5);
    pack.set_open_spread(0.00015, 5);

    EXPECT_DOUBLE_EQ(pack.open_spread(), 0.00015);
    EXPECT_DOUBLE_EQ(pack.close_spread(), -0.00010);
    EXPECT_DOUBLE_EQ(pack.spread_difference(), -0.00025);
}

TEST(SpreadPackTest, SetsBothSpreadsAtomicallyWithSharedPrecision) {
    optionx::SpreadPack pack;
    pack.set_spreads(0.00015, -0.00010, 5);

    EXPECT_EQ(pack.digits, 5);
    EXPECT_DOUBLE_EQ(pack.open_spread(), 0.00015);
    EXPECT_DOUBLE_EQ(pack.close_spread(), -0.00010);
    EXPECT_DOUBLE_EQ(pack.spread_difference(), -0.00025);
    EXPECT_TRUE(pack.is_open_spread_positive());
    EXPECT_FALSE(pack.is_close_spread_positive());
}

TEST(SpreadPackTest, HandlesZeroAndEdgeValues) {
    optionx::SpreadPack pack;
    pack.set_open_spread(0.0, 0);
    pack.set_close_spread(0.0, 0);
    EXPECT_DOUBLE_EQ(pack.open_spread(), 0.0);
    EXPECT_DOUBLE_EQ(pack.close_spread(), 0.0);

    pack.set_open_spread(2.0, 0);
    pack.set_close_spread(-3.0, 0);
    EXPECT_DOUBLE_EQ(pack.open_spread(), 2.0);
    EXPECT_DOUBLE_EQ(pack.close_spread(), -3.0);
}

TEST(SpreadPackTest, RejectsInvalidValuesAndPreservesPreviousState) {
    optionx::SpreadPack pack;
    pack.set_open_spread(0.00015, 5);
    pack.set_close_spread(-0.00010, 5);
    const auto raw = pack.raw;
    const auto digits = pack.digits;

    EXPECT_THROW(pack.set_open_spread(std::numeric_limits<double>::infinity(), 5), std::invalid_argument);
    EXPECT_THROW(pack.set_close_spread(0.000000003, 18), std::out_of_range);
    EXPECT_THROW(pack.set_open_spread(0.1, optionx::SpreadPack::max_digits + 1), std::invalid_argument);
    EXPECT_THROW(pack.set_spreads(0.0, 0.000000003, 18), std::out_of_range);

    EXPECT_EQ(pack.raw, raw);
    EXPECT_EQ(pack.digits, digits);
}

TEST(CompositeKeyTest, OrdersAcrossMinuteBuckets) {
    const auto config = make_config("trade_record_db_minute_buckets");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const std::int64_t ts_bucket0 = 59999;   // minute 0
    const std::int64_t ts_bucket1 = 60000;   // minute 1
    const std::int64_t ts_bucket2 = 120000;  // minute 2

    auto r0 = db.upsert(make_record(100, ts_bucket0, 3000, "bucket-0"));
    auto r1 = db.upsert(make_record(101, ts_bucket1, 3001, "bucket-1"));
    auto r2 = db.upsert(make_record(102, ts_bucket2, 3002, "bucket-2"));

    ASSERT_TRUE(r0.ok()) << r0.message;
    ASSERT_TRUE(r1.ok()) << r1.message;
    ASSERT_TRUE(r2.ok()) << r2.message;

    auto range = db.find_range(0, 130000);
    ASSERT_TRUE(range.ok()) << range.message;
    ASSERT_EQ(range.records.size(), 3u);

    // Should be sorted by timestamp ascending, trade_id ascending
    EXPECT_EQ(selected_timestamp_ms(range.records[0]), ts_bucket0);
    EXPECT_EQ(selected_timestamp_ms(range.records[1]), ts_bucket1);
    EXPECT_EQ(selected_timestamp_ms(range.records[2]), ts_bucket2);
}

TEST(CompositeKeyTest, ConvertsNegativeTimestampsUsingFloorMinutes) {
    EXPECT_EQ(timestamp_ms_to_unix_minutes(-1), -1);
    EXPECT_EQ(timestamp_ms_to_unix_minutes(-60000), -1);
    EXPECT_EQ(timestamp_ms_to_unix_minutes(-60001), -2);
}

TEST(CompositeKeyTest, UpdateMovesBetweenMinuteBuckets) {
    const auto config = make_config("trade_record_db_move_bucket");
    TradeRecordDB db(config);
    ASSERT_TRUE(db.is_open());

    const std::int64_t ts_old = 60000;
    const std::int64_t ts_new = 120000;

    auto original = make_record(200, ts_old, 4000, "move-bucket");
    auto write = db.upsert(original);
    ASSERT_TRUE(write.ok()) << write.message;
    const auto trade_id = write.record.trade_id;

    // Same trade_id, different minute bucket
    auto moved = make_record(200, ts_new, 4000, "move-bucket");
    moved.trade_id = trade_id;
    auto update = db.write(moved);
    ASSERT_TRUE(update.ok()) << update.message;

    auto old_range = db.find_range(0, 65000);
    ASSERT_TRUE(old_range.ok()) << old_range.message;
    EXPECT_EQ(old_range.records.size(), 0u);

    auto new_range = db.find_range(60000, 130000);
    ASSERT_TRUE(new_range.ok()) << new_range.message;
    ASSERT_EQ(new_range.records.size(), 1u);
    EXPECT_EQ(new_range.records[0].trade_id, trade_id);
    EXPECT_EQ(selected_timestamp_ms(new_range.records[0]), ts_new);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
