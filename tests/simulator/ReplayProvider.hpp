#pragma once
#ifndef OPTIONX_TEST_SIMULATOR_REPLAY_PROVIDER_HPP_INCLUDED
#define OPTIONX_TEST_SIMULATOR_REPLAY_PROVIDER_HPP_INCLUDED

/// \file ReplayProvider.hpp
/// \brief Offline owner-driven Router source shared by simulator tests.

#include <optionx_cpp/simulator_market_data.hpp>

namespace optionx::test {
namespace md = optionx::market_data;

class ReplayProvider : public md::BaseMarketDataProvider {
public:
    md::MarketDataSubscriptionHandle handle;
    subscription_callback_t pending;
    bool defer = false;
    bool reject = false;
    int unsubscribes = 0;
    std::uint64_t sequence = 0;
    bool subscribe_ticks(md::TickSubscriptionRequest request, subscription_callback_t callback) override {
        if (reject) return false;
        handle = md::MarketDataSubscriptionHandle::from_tick_request(provider_id(), ++sequence, request);
        if (defer) pending = std::move(callback);
        else callback(md::MarketDataSubscriptionResult::subscribed(handle));
        return true;
    }
    bool unsubscribe(md::MarketDataSubscriptionHandle value, subscription_callback_t callback) override {
        ++unsubscribes;
        if (callback) callback(md::MarketDataSubscriptionResult::unsubscribed(value));
        return true;
    }
    void complete() {
        auto callback = std::move(pending);
        callback(md::MarketDataSubscriptionResult::subscribed(handle));
    }
    void status(md::MarketDataStreamStatus status) {
        md::MarketDataStatusUpdate update;
        update.provider_id = provider_id(); update.subscription = handle;
        update.type = md::MarketDataType::TICKS; update.symbol = handle.symbol; update.status = status;
        if (on_market_data_status()) on_market_data_status()(std::move(update));
    }
    void emit_tick(const Tick& tick, std::uint32_t digits) {
        auto batch = std::make_unique<md::TickDataBatch>();
        batch->subscription = handle; batch->symbol = handle.symbol; batch->type = md::MarketDataType::TICKS;
        batch->price_digits = digits;
        batch->items.push_back(tick);
        if (on_tick_data()) on_tick_data()(std::move(batch));
    }
    void emit(std::uint64_t source_ms, double price, std::uint32_t digits = 2, std::uint32_t flags = 0) {
        Tick tick; tick.time_ms = source_ms; tick.reference = price;
        tick.bid = price - 1; tick.ask = price + 1; tick.received_ms = 777; tick.flags = flags;
        emit_tick(tick, digits);
    }
    void emit_pair(std::uint64_t time, double bid, double ask, std::uint32_t digits) {
        Tick tick; tick.time_ms = time; tick.bid = bid; tick.ask = ask;
        emit_tick(tick, digits);
    }
};

} // namespace optionx::test

#endif // OPTIONX_TEST_SIMULATOR_REPLAY_PROVIDER_HPP_INCLUDED
