/// \file trade_record_benchmark.cpp
/// \brief One offline case per process. See guides/trade-record-db-audit.md.

#include <optionx_cpp/storages.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#   include <windows.h>
#   include <psapi.h>
#else
#   include <sys/resource.h>
#endif

namespace {

using namespace optionx;
using namespace optionx::storage;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr std::int64_t start_ms = 1704067200000LL; // UTC Monday, 2024-01-01
constexpr std::int64_t day_ms = 86400000;
constexpr std::int64_t close_gap = 3 * day_ms;

std::uint64_t peak_bytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        throw std::runtime_error("Cannot read working set");
    }
    return counters.PeakWorkingSetSize;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage)) throw std::runtime_error("getrusage failed");
#   if defined(__APPLE__)
    return usage.ru_maxrss;
#   else
    return usage.ru_maxrss * 1024ULL;
#   endif
#endif
}

TradeRecord row(std::uint32_t i) {
    TradeRecord rec;
    rec.trade_id = i + 1;
    rec.account_id = 1;
    rec.account_type = AccountType::DEMO;
    rec.platform_type = PlatformType::INTRADE_BAR;
    rec.symbol = "S" + std::to_string(i % 4);
    rec.signal_name = "P" + std::to_string(i % 3);
    rec.currency = CurrencyType::USD;
    rec.option_id = i + 101;
    rec.duration = close_gap / 1000;
    rec.place_date = rec.open_date = start_ms + 1000LL * i;
    rec.close_date = rec.open_date + close_gap;
    rec.trade_state = i % 2 ? TradeState::LOSS : TradeState::WIN;
    rec.amount = 2;
    rec.profit = i % 2 ? -2 : 1;
    return rec;
}

void check(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

std::size_t meta_groups(const TradeMetaStats& m) {
    return m.symbol_stats.size() + m.signal_stats.size() + m.duration_stats.size() +
        m.platform_stats.size() + m.account_stats.size() + m.currency_stats.size() +
        m.hour_stats.size() + m.weekday_stats.size();
}

Json measure(TradeRecordDB& db, const std::string& task, std::uint32_t n) {
    Json out;
    out["case"] = task;
    out["rows"] = n;
    out["sizeof_stats"] = sizeof(TradeStats);
    out["sizeof_meta"] = sizeof(TradeMetaStats);
    out["second_array_bytes"] = sizeof(TradeStats::by_sec);
    out["peak_before_bytes"] = peak_bytes();
    const auto start = Clock::now();
    auto finish = [&](std::uint32_t count) {
        const auto stop = Clock::now();
        out["us"] = std::chrono::duration_cast<std::chrono::microseconds>(stop - start).count();
        out["peak_bytes"] = peak_bytes();
        out["returned"] = count;
    };

    if (task == "prepare") {
        for (std::uint32_t i = 0; i < n; ++i) {
            check(db.write(row(i)).ok(), "Fixture creation failed");
        }
        finish(n);
        check(db.count() == n, "Fixture count");
    } else if (task == "id") {
        const auto r = db.find_by_trade_id(n / 2);
        finish(r.found ? 1 : 0);
        check(r.ok() && r.record.trade_id == n / 2, "ID lookup");
    } else if (task == "broker") {
        auto rec = row(n - 1);
        rec.trade_id = 0;
        const auto r = db.upsert(rec);
        finish(r.ok() ? 1 : 0);
        check(r.ok() && r.record.trade_id == n && db.count() == n, "Broker lookup");
    } else if (task == "page" || task == "close") {
        TradeRecordQuery query;
        query.range_mode = TimeRangeMode::HALF_OPEN;
        query.fix_stale_status = false;
        const bool close = task == "close";
        query.time_field = close ? TradeRecordTimeField::CLOSE_DATE : TradeRecordTimeField::AUTO;
        query.start_ms = start_ms + (close ? close_gap : 0);
        query.stop_ms = query.start_ms + (close ? 20000LL : n * 1000LL);
        query.offset = close ? 0 : n / 2;
        query.limit = 20;
        auto r = db.find_records(query);
        finish(static_cast<std::uint32_t>(r.records.size()));
        check(r.ok(), "Range query failed");
        bool exact = r.records.size() == query.limit;
        for (std::size_t i = 0; i < r.records.size(); ++i) {
            exact = exact && r.records[i].trade_id == i + 1 + query.offset;
        }
        out["exact"] = exact;
        if (!exact && !close) throw std::runtime_error("Wrong page");
    } else {
        TradeRecordQuery query;
        query.fix_stale_status = false;
        auto r = db.find_records(query);
        check(r.ok() && r.records.size() == n, "History selection");
        TradeStatsConfig config;
        config.start_balance = 10000000;
        if (task == "meta") {
            auto meta = TradeMetaStatsCalculator::calc(r.records, config);
            const auto groups = meta_groups(meta);
            finish(static_cast<std::uint32_t>(groups));
            check(meta.symbol_stats.size() == 4 && meta.signal_stats.size() == 3, "Meta groups");
            check(meta.symbol_stats.front().total.wins == n / 4, "Meta symbol wins");
            out["fixed_group_bytes"] = groups * sizeof(TradeStats);
        } else {
            check(task == "winrate" || task == "groups" || task == "clock" || task == "equity",
                "Unknown case");
            auto stats = TradeStatsCalculator::calc(r.records, config);
            finish(static_cast<std::uint32_t>(stats->total.trades));
            check(stats->total.trades == n && stats->total.winrate == 0.5, "Winrate");
            check(stats->total_profit == -0.5 * n, "Net profit");
            check(stats->by_symbol.size() == 4 && stats->by_signal.size() == 3 &&
                stats->by_symbol.at("S0").wins == n / 4 &&
                stats->by_signal.at("P0").trades == (n + 2) / 3, "Independent groups");
            check(stats->by_sec[0].trades == (n + 86399) / 86400 &&
                stats->by_hour[0].trades == (n / 86400) * 3600 + std::min(n % 86400, 3600u),
                "UTC buckets");
            check(stats->equity_curve.y_value.back() == config.start_balance - n / 2 &&
                stats->max_absolute_drawdown == n / 2 + 1 &&
                stats->free_funds_curve.y_value.back() == config.start_balance - n / 2,
                "Curves");
            out["winrate"] = stats->total.winrate;
            out["net"] = stats->total_profit;
            out["drawdown"] = stats->max_absolute_drawdown;
        }
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 3, "Expected case and row count");
        const std::string task = argv[1];
        const auto count = std::stoul(argv[2]);
        check(count == 1000 || count == 10000 || count == 100000 || count == 1000000,
              "Expected 1000, 10000, 100000 or 1000000");
        const auto root = std::filesystem::current_path() /
            ("optionx-benchmark-" + std::to_string(count));
        const auto marker = root / "synthetic.txt";
        if (task == "prepare") {
            check(std::filesystem::create_directory(root), "Use a fresh scratch directory");
        } else {
            std::string signature;
            std::ifstream(marker) >> signature;
            check(signature == "optionx-fixture-" + std::to_string(count), "Missing fixture");
        }
        auto config = TradeRecordDB::default_config();
        config.pathname = (root / "records").string();
        config.relative_to_exe = false;
        config.size_upper = 4LL * 1024 * 1024 * 1024;
        config.sync_durable = task != "prepare";
        TradeRecordDB db(config);
        check(db.is_open(), "Database open failed");
        if (task != "prepare") check(db.count() == count, "Fixture row count");
        auto result = measure(db, task, static_cast<std::uint32_t>(count));
        db.shutdown();
        if (task == "prepare") {
            std::ofstream(marker) << "optionx-fixture-" << count;
        }
        std::cout << result.dump() << '\n';
        return result.value("exact", true) ? 0 : 2;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
