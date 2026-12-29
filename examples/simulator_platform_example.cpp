#include <optionx_cpp/platforms/SimulatorPlatform.hpp>

#include <iostream>

namespace md = optionx::market_data;

// A real host can substitute any compatible registered tick provider.
class Replay final : public md::BaseMarketDataProvider {
public:
    bool subscribe_ticks(md::TickSubscriptionRequest request, subscription_callback_t done) override {
        handle = md::MarketDataSubscriptionHandle::from_tick_request(provider_id(), 1, request);
        done(md::MarketDataSubscriptionResult::subscribed(handle));
        return true;
    }
    bool unsubscribe(md::MarketDataSubscriptionHandle value, subscription_callback_t done) override {
        if (done) done(md::MarketDataSubscriptionResult::unsubscribed(value));
        return true;
    }
    void ready() {
        md::MarketDataStatusUpdate status;
        status.provider_id = provider_id();
        status.subscription = handle;
        status.type = md::MarketDataType::TICKS;
        status.symbol = handle.symbol;
        status.status = md::MarketDataStreamStatus::READY;
        on_market_data_status()(std::move(status));
    }
    void tick(std::uint64_t time, double price) {
        auto batch = std::make_unique<md::TickDataBatch>();
        batch->subscription = handle;
        batch->symbol = handle.symbol;
        batch->type = md::MarketDataType::TICKS;
        batch->price_digits = 5;
        auto& quote = batch->items.emplace_back();
        quote.time_ms = time;
        quote.reference = price;
        on_tick_data()(std::move(batch));
    }
private:
    md::MarketDataSubscriptionHandle handle;
};

int main() {
    using namespace optionx;
    auto feed = std::make_shared<Replay>();
    md::MarketDataRouter router;
    const md::MarketDataProviderId key{1};
    if (!router.register_provider(key, *feed)) return 1;

    auto config = std::make_unique<platforms::simulator::Config>();
    config->identity = {"offline", 17, "scenario-1"};
    config->account = {"paper", CurrencyType::USD, 2, 10000};
    config->policy.symbols["EURUSD"] = {};
    config->policy.defaults.payout = 0.8;
    config->policy.defaults.min_stake_minor = 1;
    config->policy.defaults.max_stake_minor = 10000;
    config->sources.push_back({key, "EURUSD", "EURUSD"});

    platforms::SimulatorPlatform simulator;
    platforms::BaseTradingPlatform& platform = simulator;
    if (!platform.configure(std::move(config)) || !simulator.bind_market_data(router, feed)) return 2;
    platform.run(false);
    if (!platform.is_connected()) return 3;

    platforms::BaseTradingApi& api = platform;
    int opened = 0, won = 0;
    api.on_trade_result() = [&](auto request, auto result) {
        std::cout << request->trade_id << ' ' << result->option_hash << ' '
                  << to_str(result->trade_state) << " net=" << result->profit << '\n';
        if (result->trade_state == TradeState::OPEN_SUCCESS) ++opened;
        if (result->trade_state == TradeState::WIN && result->profit == 8) ++won;
    };
    auto trade = std::make_unique<TradeRequest>();
    trade->trade_id = 101;
    trade->account_id = 17;
    trade->account_type = AccountType::DEMO;
    trade->currency = CurrencyType::USD;
    trade->symbol = "EURUSD";
    trade->option_type = OptionType::SPRINT;
    trade->order_type = OrderType::BUY;
    trade->duration = 60;
    trade->amount = 10;
    feed->ready();
    feed->tick(1000, 1.08000);
    if (!api.place_trade(std::move(trade)) || !simulator.advance_to(1000)) return 4;
    feed->tick(61000, 1.08001);
    if (!simulator.advance_to(61000)) return 5;
    const auto balance = platform.get_info<double>(AccountInfoType::BALANCE);
    std::cout << "USD balance=" << balance << '\n';
    platform.shutdown();
    router.shutdown();
    return opened == 1 && won == 1 && balance == 108 ? 0 : 6;
}
