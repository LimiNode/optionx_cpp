#include <gtest/gtest.h>
#include <optionx_cpp/storages.hpp>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace {

using namespace optionx;
using namespace optionx::storage;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using Rows = mdbxc::KeyValueTable<std::uint64_t, Bytes>;

struct LegacyMeta {
    std::uint64_t version = 1;
    std::uint32_t next = 46;
    std::int64_t last_update_ms = 1712345600777;
};

constexpr std::int64_t date = 1712345600125;
constexpr auto high = TradeId{1} << 32;

mdbxc::Config config(const fs::path& path, bool read_only = false) {
    auto result = TradeRecordDB::default_config();
    result.pathname = path.string();
    result.relative_to_exe = false;
    result.read_only = read_only;
    return result;
}

class HistoryMigrationTest : public ::testing::Test {
protected:
    fs::path root;
    void SetUp() override {
        root = fs::current_path() / ("history_fixture_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(fs::create_directory(root));
    }
    void TearDown() override {
        if (!root.empty() && root.parent_path() == fs::current_path() &&
            root.filename().string().find("history_fixture_") == 0) {
            std::error_code ec;
            fs::remove_all(root, ec);
            EXPECT_FALSE(ec) << ec.message();
        }
    }
};

Bytes read_data(const fs::path& directory) {
    std::ifstream file(directory / "mdbx.dat", std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(file), {});
}

void mark_v1(Bytes& bytes) {
    const std::uint16_t version = 1;
    std::memcpy(bytes.data() + sizeof(std::uint32_t), &version, sizeof(version));
}

// v1 OXTR differs only in the ID following magic + version.
Bytes old_trade(TradeRecord record) {
    auto bytes = record.to_bytes();
    mark_v1(bytes);
    const auto offset = sizeof(std::uint32_t) + sizeof(std::uint16_t);
    const auto id = static_cast<std::uint32_t>(record.trade_id);
    bytes.erase(bytes.begin() + offset, bytes.begin() + offset + sizeof(TradeId) - sizeof(id));
    std::memcpy(bytes.data() + offset, &id, sizeof(id));
    return bytes;
}

void make_trades(const fs::path& path, bool duplicate_uid = false) {
    auto con = mdbxc::Connection::create(config(path));
    Rows rows(con, "trade_records");
    mdbxc::ValueTable<LegacyMeta> meta(con, "trade_record_meta");
    mdbxc::KeyValueTable<std::uint64_t, std::uint64_t> ids(con, "trade_record_trade_id_index");
    mdbxc::KeyValueTable<std::int64_t, std::uint64_t> uids(con, "trade_record_uid_index");
    LegacyMeta legacy;
    std::memset(&legacy, 0xee, sizeof(legacy)); // v1 padding is not part of next_id.
    legacy.version = 1;
    legacy.next = 46;
    legacy.last_update_ms = date;
    meta.set(legacy);
    for (std::uint32_t id : {42u, 44u}) {
        TradeRecord r;
        r.trade_id = id;
        r.signal_id = 7;
        r.unique_id = (id == 42 || duplicate_uid) ? 801 : 802;
        r.place_date = date;
        r.close_date = date + 90000000;
        r.symbol = "EURUSD";
        r.currency = CurrencyType::USD;
        r.trade_state = TradeState::WIN;
        r.profit = 8.25;
        const auto key = detail::make_composite_key(detail::timestamp_ms_to_unix_minutes(date), id);
        rows.insert_or_assign(key, old_trade(r));
        ids.insert_or_assign(id, key);
        uids.insert_or_assign(r.unique_id, key);
    }
    // A rebuild must ignore stale, non-authoritative links.
    uids.insert_or_assign(803, 1);
}

void make_signals(const fs::path& path, bool duplicate_owner = false) {
    auto con = mdbxc::Connection::create(config(path));
    Rows rows(con, "signal_records");
    mdbxc::ValueTable<LegacyMeta> meta(con, "signal_record_meta");
    mdbxc::KeyValueTable<std::uint32_t, std::uint64_t> ids(con, "signal_record_signal_id_index");
    mdbxc::KeyValueTable<std::uint32_t, std::uint64_t> links(con, "signal_record_trade_id_index");
    meta.set({1, 8, date});
    for (std::uint32_t id = 7; id <= (duplicate_owner ? 8u : 7u); ++id) {
        SignalRecord signal;
        signal.signal_id = id;
        signal.create_date = date;
        signal.trade_ids = {42, 44};
        auto bytes = signal.to_bytes();
        mark_v1(bytes);
        // v1 OXSR ends with a u32 count followed by u32 links.
        bytes.resize(bytes.size() - signal.trade_ids.size() * sizeof(TradeId));
        for (auto value : signal.trade_ids) {
            const auto link = static_cast<std::uint32_t>(value);
            const auto pos = bytes.size();
            bytes.resize(pos + sizeof(link));
            std::memcpy(bytes.data() + pos, &link, sizeof(link));
        }
        const auto key = signal_detail::make_composite_key(
            signal_detail::timestamp_ms_to_unix_minutes(date), id);
        rows.insert_or_assign(key, bytes);
        ids.insert_or_assign(id, key);
        links.insert_or_assign(42, key);
        links.insert_or_assign(44, key);
    }
}

void verify_copies(const fs::path& source, const fs::path& root) {
    const auto trades = source / "trades";
    const auto signals = source / "signals";
    const auto before_trades = read_data(trades);
    const auto before_signals = read_data(signals);
    ASSERT_FALSE(before_trades.empty());
    ASSERT_FALSE(before_signals.empty());
    const auto out = root / "trade_copy";
    const auto out_signals = root / "signal_copy";
    const auto t = HistoryMigration::copy_trades_v1(trades, out);
    ASSERT_TRUE(t.ok()) << t.message;
    EXPECT_EQ(t.records, 2u);
    const auto s = HistoryMigration::copy_signals_v1(signals, out_signals);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(s.records, 1u);
    EXPECT_EQ(read_data(trades), before_trades);
    EXPECT_EQ(read_data(signals), before_signals);
    {
        TradeRecordDB db(config(out));
        ASSERT_TRUE(db.is_open());
        ASSERT_EQ(db.count(), 2u);
        EXPECT_EQ(db.find_by_uid(801).record.trade_id, 42u);
        EXPECT_EQ(db.find_by_uid(802).record.trade_id, 44u);
        EXPECT_EQ(db.find_by_uid(803).status, StorageStatus::NOT_FOUND);
        auto record = db.find_by_trade_id(42).record;
        EXPECT_EQ(record.signal_id, 7u);
        EXPECT_EQ(record.place_date, date);
        EXPECT_EQ(record.close_date, date + 90000000);
        EXPECT_EQ(record.symbol, "EURUSD");
        EXPECT_EQ(record.trade_state, TradeState::WIN);
        EXPECT_DOUBLE_EQ(record.profit, 8.25);
        record.trade_id = db.get_trade_id();
        ASSERT_EQ(record.trade_id, high);
        record.unique_id = 804;
        ASSERT_TRUE(db.write(record).ok());
    }
    {
        TradeRecordDB db(config(out));
        EXPECT_EQ(db.get_trade_id(), high + 1);
        EXPECT_EQ(db.find_by_uid(804).record.trade_id, high);
    }
    SignalRecordDB db(config(out_signals));
    ASSERT_TRUE(db.is_open());
    EXPECT_EQ(db.find_by_signal_id(7).record.trade_ids, (std::vector<TradeId>{42, 44}));
    EXPECT_EQ(db.find_by_trade_id(42).record.signal_id, 7u);
    EXPECT_EQ(db.find_by_trade_id(44).record.signal_id, 7u);
    EXPECT_EQ(db.find_by_trade_id(high + 42).status, StorageStatus::NOT_FOUND);
    EXPECT_EQ(db.get_signal_id(), 8u);
}

TEST_F(HistoryMigrationTest, CopiesV1ToFreshV2EnvironmentsAndRebuildsIndexes) {
    make_trades(root / "trades");
    make_signals(root / "signals");
    verify_copies(root, root);
}

TEST_F(HistoryMigrationTest, VerifiesIndependentLegacyWriterWhenProvided) {
    const auto* path = std::getenv("OPTIONX_SYNTHETIC_V1_FIXTURE");
    if (!path) GTEST_SKIP() << "Optional fixture: tests/support/history_v1_writer.cc";
    verify_copies(fs::path(path), root);
}

TEST_F(HistoryMigrationTest, OrdinaryOpenRefusesLegacyAndUnknownVersions) {
    const auto trades = root / "trades";
    const auto signals = root / "signals";
    make_trades(trades);
    make_signals(signals);
    for (bool ro : {true, false}) {
        EXPECT_FALSE(TradeRecordDB(config(trades, ro)).is_open());
        EXPECT_FALSE(SignalRecordDB(config(signals, ro)).is_open());
    }
    {
        auto con = mdbxc::Connection::create(config(trades));
        mdbxc::ValueTable<LegacyMeta> meta(con, "trade_record_meta");
        EXPECT_EQ(meta.get().version, 1u);
        meta.set({99, 46, date});
    }
    EXPECT_FALSE(TradeRecordDB(config(trades)).is_open());
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, root / "unknown").ok());
    EXPECT_FALSE(fs::exists(root / "unknown"));
    {
        auto con = mdbxc::Connection::create(config(trades));
        mdbxc::ValueTable<LegacyMeta> meta(con, "trade_record_meta");
        EXPECT_EQ(meta.get().version, 99u);
        meta.clear();
    }
    EXPECT_FALSE(TradeRecordDB(config(trades)).is_open());
}

TEST_F(HistoryMigrationTest, NeverOverwritesOrPublishesPartialHistory) {
    const auto trades = root / "trades";
    const auto signals = root / "signals";
    make_trades(trades, true);
    make_signals(signals, true);
    const auto source = read_data(trades);
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, trades).ok());
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, signals).ok());
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, trades / "child").ok());
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, root / "bad").ok());
    EXPECT_FALSE(fs::exists(root / "bad"));
    EXPECT_EQ(read_data(trades), source);
    EXPECT_FALSE(HistoryMigration::copy_signals_v1(signals, root / "bad_links").ok());
    EXPECT_FALSE(fs::exists(root / "bad_links"));
}

TEST_F(HistoryMigrationTest, RejectsInconsistentKeyAndMixedFormat) {
    const auto trades = root / "trades";
    make_trades(trades);
    const auto key = detail::make_composite_key(detail::timestamp_ms_to_unix_minutes(date), 44);
    TradeRecord rec;
    rec.trade_id = 45;
    rec.place_date = date;
    {
        auto con = mdbxc::Connection::create(config(trades));
        Rows(con, "trade_records").insert_or_assign(key, old_trade(rec));
    }
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, root / "bad_key").ok());
    EXPECT_FALSE(fs::exists(root / "bad_key"));
    rec.trade_id = 44;
    {
        auto con = mdbxc::Connection::create(config(trades));
        Rows(con, "trade_records").insert_or_assign(key, rec.to_bytes());
    }
    EXPECT_FALSE(HistoryMigration::copy_trades_v1(trades, root / "mixed").ok());
    EXPECT_FALSE(fs::exists(root / "mixed"));
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
