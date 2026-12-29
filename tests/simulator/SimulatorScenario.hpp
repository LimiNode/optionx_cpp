#pragma once
#ifndef OPTIONX_TEST_SIMULATOR_SCENARIO_HPP_INCLUDED
#define OPTIONX_TEST_SIMULATOR_SCENARIO_HPP_INCLUDED

/// \file SimulatorScenario.hpp
/// \brief One offline account, ordered ticks through a real Router and a manual owner.

#include <optionx_cpp/platforms.hpp>
#include "ReplayProvider.hpp"

namespace optionx::test {

struct SimulatorScenario {
    std::shared_ptr<ReplayProvider> feed = std::make_shared<ReplayProvider>();
    market_data::MarketDataRouter router;
    platforms::SimulatorPlatform platform;
    platforms::BaseTradingPlatform& base = platform;
    platforms::BaseTradingApi& api = platform;

    static std::unique_ptr<platforms::simulator::Config> config(
            std::string instance = "desk", std::string run = "first") {
        auto value = std::make_unique<platforms::simulator::Config>();
        value->identity = {std::move(instance), 17, std::move(run)};
        value->account = {"paper", CurrencyType::USD, 3, 100000};
        value->policy.symbols["EURUSD"] = {};
        value->policy.allowed_expiry = {1, 60};
        value->policy.defaults.available = true;
        value->policy.defaults.min_stake_minor = 1;
        value->policy.defaults.max_stake_minor = 100000;
        value->policy.defaults.payout = 0.8;
        value->sources.push_back({market_data::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD",
            MarketPriceType::REFERENCE, 2, 0});
        return value;
    }

    static auto order(TradeId id, OrderType side = OrderType::BUY) {
        auto request = std::make_unique<TradeRequest>();
        request->account_id = 17;
        request->trade_id = id;
        request->account_type = AccountType::DEMO;
        request->currency = CurrencyType::USD;
        request->symbol = "EURUSD";
        request->option_type = OptionType::SPRINT;
        request->order_type = side;
        request->amount = 1.235;
        request->duration = 1;
        return request;
    }

    bool start(std::unique_ptr<platforms::simulator::Config> value = config()) {
        if (!router.register_provider(market_data::MarketDataProviderId{1}, *feed) ||
            !base.configure(std::move(value)) || !platform.bind_market_data(router, feed)) return false;
        base.run(false);
        feed->status(market_data::MarketDataStreamStatus::READY);
        return base.is_connected();
    }
};

} // namespace optionx::test

#endif // OPTIONX_TEST_SIMULATOR_SCENARIO_HPP_INCLUDED
