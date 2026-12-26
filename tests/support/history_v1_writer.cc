// Compile this fixture generator against OptionX 84b8b2de, not the current headers.
#include <optionx_cpp/storages.hpp>
#include <filesystem>

int main() {
    using namespace optionx;
    static_assert(sizeof(TradeRecord::trade_id) == 4, "Expected the original v1 writer");
    const auto root = std::filesystem::current_path() / "synthetic-v1";
    if (!std::filesystem::create_directory(root)) return 1;
    auto config = storage::TradeRecordDB::default_config();
    config.relative_to_exe = false;
    config.pathname = (root / "trades").string();
    storage::TradeRecordDB trades(config);
    TradeRecord rec;
    rec.trade_id = 42;
    rec.signal_id = 7;
    rec.unique_id = 801;
    rec.place_date = 1712345600125;
    rec.close_date = rec.place_date + 90000000;
    rec.symbol = "EURUSD";
    rec.currency = CurrencyType::USD;
    rec.trade_state = TradeState::WIN;
    rec.profit = 8.25;
    if (!trades.write(rec).ok() || trades.get_trade_id() != 43) return 2;
    rec.trade_id = 44;
    rec.unique_id = 802;
    if (!trades.write(rec).ok() || trades.get_trade_id() != 45) return 3;
    config.pathname = (root / "signals").string();
    storage::SignalRecordDB signals(config);
    SignalRecord signal;
    signal.create_date = rec.place_date;
    signal.signal_id = rec.signal_id;
    signal.trade_ids = {42, 44};
    return signals.write(signal).ok() ? 0 : 4;
}
