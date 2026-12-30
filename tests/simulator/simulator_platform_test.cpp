#include <gtest/gtest.h>
#include "SimulatorScenario.hpp"

#include <future>
#include <limits>
#include <thread>

namespace {
using namespace optionx;
using Scenario = optionx::test::SimulatorScenario;

TEST(SimulatorPlatform, ManualOnlyCredentialFreeAndScopedAccount) {
    Scenario s;
    EXPECT_FALSE(s.base.configure_auth({}));
    EXPECT_FALSE(s.base.configure({}));
    EXPECT_FALSE(s.api.place_trade(Scenario::order(1)));
    auto invalid = Scenario::config();
    invalid->identity.run_id.clear();
    EXPECT_FALSE(s.base.configure(std::move(invalid)));
    ASSERT_TRUE(s.base.configure(Scenario::config()));
    EXPECT_FALSE(s.base.configure(Scenario::config()));
    EXPECT_FALSE(s.platform.bind_market_data(s.router, s.feed));
    s.base.run(false);
    EXPECT_FALSE(s.base.is_connected());
    ASSERT_TRUE(s.router.register_provider(market_data::MarketDataProviderId{1}, *s.feed));
    ASSERT_TRUE(s.platform.bind_market_data(s.router, s.feed));
    s.base.run(true);
    EXPECT_FALSE(s.base.is_connected());
    s.base.run(false);
    EXPECT_TRUE(s.base.is_connected());
    EXPECT_EQ(s.base.platform_type(), PlatformType::SIMULATOR);
    EXPECT_EQ(s.base.get_info<AccountType>(AccountInfoType::ACCOUNT_TYPE), AccountType::DEMO);
    EXPECT_EQ(s.base.get_info<CurrencyType>(AccountInfoType::CURRENCY), CurrencyType::USD);
    EXPECT_DOUBLE_EQ(s.base.get_info<double>(AccountInfoType::BALANCE), 100);
    auto request = Scenario::order(1);
    AccountInfoRequest payout(request, AccountInfoType::PAYOUT);
    EXPECT_DOUBLE_EQ(s.base.get_info<double>(payout), 0.8);
    payout.account_id = 18;
    EXPECT_TRUE(std::isnan(s.base.get_info<double>(payout)));
    EXPECT_TRUE(std::isnan(s.base.get_info<double>(AccountInfoType::PAYOUT)));
    EXPECT_TRUE(std::isnan(s.base.get_info<double>(AccountInfoType::BONUS)));
    EXPECT_FALSE(s.platform.advance_to(-1));
    s.base.shutdown();
    EXPECT_TRUE(s.base.is_stopped());
    EXPECT_FALSE(s.base.is_connected());
    s.base.run(false);
    EXPECT_FALSE(s.platform.advance_to(1));
}

TEST(SimulatorPlatform, NativeMoneyAndDistinctPhysicalOutcomesThroughBaseApi) {
    Scenario s;
    ASSERT_TRUE(s.start());
    std::vector<TradeResult> callbacks;
    std::shared_ptr<BaseAccountInfoData> opening;
    unsigned conditions = 0;
    s.base.on_trading_condition() = [&](const TradingConditionUpdate& update) {
        ++conditions;
        EXPECT_EQ(update.symbol, "EURUSD");
        EXPECT_EQ(update.timestamp, 1);
        EXPECT_EQ(update.payout, 0.8);
        EXPECT_EQ(update.min_amount, 0.001);
    };
    s.base.on_account_info() = [&](const AccountInfoUpdate& update) {
        EXPECT_EQ(update.account_id, 17);
        if (!opening && update.status == AccountUpdateStatus::OPEN_TRADES_CHANGED)
            opening = update.account_info;
    };
    s.api.on_trade_result() = [&](auto request, auto result) {
        EXPECT_EQ(request->trade_id, result->trade_id);
        EXPECT_EQ(request->signal_id, 42u);
        callbacks.push_back(*result);
    };
    for (TradeId id : {101,102,103}) {
        auto request = Scenario::order(id, id == 102 ? OrderType::SELL : OrderType::BUY);
        request->signal_id = 42;
        if (id == 103) request->duration = 2;
        ASSERT_TRUE(s.api.place_trade(std::move(request)));
    }
    EXPECT_FALSE(s.api.place_trade(Scenario::order(101)));
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);
    EXPECT_TRUE(callbacks.empty());
    s.feed->emit(1000, 10.00);
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_EQ(callbacks.size(), 3u);
    EXPECT_EQ(conditions, 3u);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 3705);
    EXPECT_EQ(callbacks[0].trade_state, TradeState::OPEN_SUCCESS);
    EXPECT_NE(callbacks[0].option_hash, callbacks[1].option_hash);
    s.feed->emit(2000, 10.01);
    ASSERT_TRUE(s.platform.advance_to(2000));
    s.feed->emit(3000, 10.00);
    ASSERT_TRUE(s.platform.advance_to(3000));
    s.base.process();
    s.base.shutdown();
    ASSERT_EQ(callbacks.size(), 6u);
    EXPECT_EQ(callbacks[3].trade_state, TradeState::WIN);
    EXPECT_EQ(callbacks[4].trade_state, TradeState::LOSS);
    EXPECT_EQ(callbacks[5].trade_state, TradeState::STANDOFF);
    EXPECT_DOUBLE_EQ(callbacks[3].profit, 0.988);
    EXPECT_DOUBLE_EQ(callbacks[4].profit, -1.235);
    EXPECT_DOUBLE_EQ(callbacks[5].profit, 0);
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 99753);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);
    ASSERT_TRUE(opening);
    EXPECT_EQ(opening->get_info<std::int64_t>(AccountInfoType::OPEN_TRADES), 1);
    EXPECT_EQ(opening->get_info<double>(AccountInfoType::BALANCE), 100);
}

TEST(SimulatorPlatform, CoarseAndFineStepsObserveOpeningAtEconomicTime) {
    auto replay = [](bool fine) {
        Scenario s;
        auto settings = Scenario::config();
        settings->execution.open_delay_ms = 25;
        settings->execution.response_delay_ms = 10;
        settings->execution.max_quote_age_ms = 1100;
        settings->sources[0].max_quote_age_ms = 1100;
        EXPECT_TRUE(s.start(std::move(settings)));
        std::vector<std::pair<TradeState, std::int64_t>> log;
        s.api.on_trade_result() = [&](auto, auto result) {
            log.emplace_back(result->trade_state, s.platform.now_ms());
            EXPECT_EQ(result->place_date, 1000);
            EXPECT_EQ(result->open_date, 1025);
            EXPECT_EQ(result->close_date, 2025);
        };
        s.feed->emit(1000, 1.25);
        EXPECT_TRUE(s.api.place_trade(Scenario::order(7)));
        EXPECT_TRUE(s.platform.advance_to(1000));
        EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 1235);
        EXPECT_TRUE(log.empty());
        if (fine) {
            EXPECT_TRUE(s.platform.advance_to(1025));
            EXPECT_TRUE(s.platform.advance_to(2025));
            EXPECT_TRUE(s.platform.advance_to(2035));
        }
        EXPECT_TRUE(s.platform.advance_to(4000));
        s.base.shutdown();
        return log;
    };
    const auto coarse = replay(false);
    ASSERT_EQ(coarse.size(), 2u);
    EXPECT_EQ(coarse[0].first, TradeState::OPEN_SUCCESS);
    EXPECT_EQ(coarse[0].second, 1025);
    EXPECT_EQ(coarse[1].first, TradeState::STANDOFF);
    EXPECT_EQ(coarse[1].second, 2035);
    EXPECT_EQ(coarse, replay(true));
}

TEST(SimulatorPlatform, ResultAndHistoryCannotBypassDeliveryOrScope) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.response_delay_ms = 25;
    ASSERT_TRUE(s.start(std::move(config)));
    TradeResultQuery key;
    s.api.on_trade_result() = [&](auto, auto result) {
        key.trade_id = result->trade_id;
        key.option_id = result->option_id;
        key.option_hash = result->option_hash;
    };
    s.feed->emit(1000, 10);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(20)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_FALSE(key.option_hash.empty());
    s.feed->emit(2000, 11);
    ASSERT_TRUE(s.platform.advance_to(2000));
    EXPECT_EQ(s.base.get_info<double>(AccountInfoType::BALANCE), 100.988);
    std::vector<TradeResult> results;
    const auto collect = [&](auto result) { results.push_back(*result); };
    ASSERT_TRUE(s.api.fetch_trade_result(key, {}, collect));
    TradeHistoryResult history;
    ASSERT_TRUE(s.api.fetch_trade_history([&](auto value) { history = std::move(value); }));
    auto wrong = key;
    wrong.option_hash.clear();
    EXPECT_FALSE(s.api.fetch_trade_result(wrong, {}, collect));
    wrong = key;
    ++wrong.trade_id;
    ASSERT_TRUE(s.api.fetch_trade_result(wrong, {}, collect));
    wrong = key;
    ++wrong.option_id;
    ASSERT_TRUE(s.api.fetch_trade_result(wrong, {}, collect));
    auto other = key;
    other.option_hash += "0";
    ASSERT_TRUE(s.api.fetch_trade_result(other, {}, collect));
    s.base.process();
    ASSERT_EQ(results.size(), 4u);
    EXPECT_EQ(results[0].trade_state, TradeState::WAITING_CLOSE);
    EXPECT_EQ(results[0].profit, 0);
    for (auto i : {1,2,3}) {
        EXPECT_EQ(results[i].trade_state, TradeState::CHECK_ERROR);
        EXPECT_EQ(results[i].error_code, TradeErrorCode::INVALID_REQUEST);
    }
    ASSERT_TRUE(history.success);
    EXPECT_TRUE(history.records.empty()); // BaseTradingApi exposes closed history only.
    ASSERT_TRUE(s.platform.advance_to(2025));
    key.trade_id = 0;
    key.option_id = 0;
    ASSERT_TRUE(s.api.fetch_trade_result(key, {}, collect));
    TradeHistoryRequest window;
    window.start_ms = 500;
    window.stop_ms = 1000;
    window.range_mode = TimeRangeMode::HALF_OPEN;
    window.time_field = TradeRecordTimeField::OPEN_DATE;
    ASSERT_TRUE(s.api.fetch_trade_history(window, [&](auto value) { history = std::move(value); }));
    s.base.process();
    ASSERT_EQ(results.size(), 5u);
    EXPECT_EQ(results.back().trade_id, 20u);
    EXPECT_EQ(results.back().trade_state, TradeState::WIN);
    EXPECT_DOUBLE_EQ(results.back().profit, 0.988);
    EXPECT_TRUE(history.records.empty());
    window.range_mode = TimeRangeMode::CLOSED;
    window.comment = "offline export";
    ASSERT_TRUE(s.api.fetch_trade_history(window, [&](auto value) { history = std::move(value); }));
    s.base.process();
    ASSERT_EQ(history.records.size(), 1u);
    EXPECT_EQ(history.records.front().trade_id, 20u);
    EXPECT_EQ(history.records.front().option_hash, key.option_hash);
    EXPECT_EQ(history.records.front().comment, "offline export");
    EXPECT_EQ(history.records.front().trade_state, TradeState::WIN);
    window.range_mode = static_cast<TimeRangeMode>(99);
    EXPECT_FALSE(s.api.fetch_trade_history(window, [](auto) {}));
}

TEST(SimulatorPlatform, InstanceAndRunScopeOwnTheCallbacksAndRepeatedCommandNumbers) {
    Scenario a, b, restart;
    ASSERT_TRUE(a.start());
    ASSERT_TRUE(b.start(Scenario::config("other")));
    ASSERT_TRUE(restart.start(Scenario::config("desk", "second")));
    std::vector<TradeResult> left, right;
    a.api.on_trade_id() = [] { return TradeId{111}; };
    b.api.on_trade_id() = [] { return TradeId{222}; };
    a.api.on_trade_result() = [&](auto, auto v) { left.push_back(*v); };
    b.api.on_trade_result() = [&](auto, auto v) { right.push_back(*v); };
    for (auto* s : {&a, &b, &restart}) {
        s->feed->emit(1, 10);
        ASSERT_TRUE(s->api.place_trade(Scenario::order(s == &restart ? 111 : 0)));
        ASSERT_TRUE(s->platform.advance_to(1));
    }
    ASSERT_EQ(left.size(), 1u);
    ASSERT_EQ(right.size(), 1u);
    EXPECT_EQ(left[0].trade_id, 111u);
    EXPECT_EQ(right[0].trade_id, 222u);
    EXPECT_EQ(left[0].option_id, right[0].option_id);
    EXPECT_NE(left[0].option_hash, right[0].option_hash);
    a.base.shutdown();
    EXPECT_FALSE(a.api.place_trade(Scenario::order(3)));
    TradeResultQuery foreign;
    foreign.option_hash = left[0].option_hash;
    int checked = 0;
    for (auto* s : {&b, &restart}) {
        ASSERT_TRUE(s->api.fetch_trade_result(foreign, {}, [&](auto value) {
            EXPECT_EQ(value->trade_state, TradeState::CHECK_ERROR);
            ++checked;
        }));
        s->base.process();
    }
    EXPECT_EQ(checked, 2);
}

TEST(SimulatorPlatform, LateIngressStaleQuoteAndRetiredSourceDoNotSettleOpenRisk) {
    for (int mode = 0; mode != 4; ++mode) {
        SCOPED_TRACE(mode);
        Scenario s;
        ASSERT_TRUE(s.start());
        std::vector<TradeResult> received;
        s.api.on_trade_result() = [&](auto, auto r) { received.push_back(*r); };
        s.feed->emit(1000, 10);
        ASSERT_TRUE(s.api.place_trade(Scenario::order(1)));
        ASSERT_TRUE(s.platform.advance_to(1000));
        if (mode == 0) s.feed->emit(2000, 11); // Owner receives this after expiry.
        if (mode == 1) s.feed->emit(1999, 11);
        if (mode == 2) {
            s.feed->status(market_data::MarketDataStreamStatus::DISCONNECTED);
            s.feed->status(market_data::MarketDataStreamStatus::READY);
            s.feed->emit(2000, 11);
        }
        if (mode == 3) {
            ASSERT_TRUE(s.platform.unbind_market_data());
            ASSERT_TRUE(s.platform.bind_market_data(s.router, s.feed));
            s.feed->status(market_data::MarketDataStreamStatus::READY);
            s.feed->emit(2000, 11);
        }
        ASSERT_TRUE(s.platform.advance_to(mode == 0 ? 2001 : 2000));
        s.feed->emit(2000, 12);
        ASSERT_TRUE(s.platform.advance_to(3000));
        int reads = 0;
        ASSERT_TRUE(s.api.fetch_trade_history([&](auto history) {
            ++reads;
            EXPECT_TRUE(history.success);
            EXPECT_TRUE(history.records.empty());
        }));
        s.base.process();
        EXPECT_EQ(reads, 1);
        s.base.shutdown();
        ASSERT_EQ(received.size(), 2u);
        EXPECT_EQ(received.back().trade_state, TradeState::CHECK_ERROR);
        EXPECT_EQ(received.back().live_state, TradeState::IN_PROGRESS);
        EXPECT_EQ(received.back().profit, 0);
        EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100000);
        EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 1235);
    }
}


TEST(SimulatorPlatform, CancellationBeforeExecutionDiffersFromRejection) {
    Scenario s;
    ASSERT_TRUE(s.start());
    int local = 0, global = 0, canceled = 0, completed = 0;
    s.api.on_trade_result() = [&](auto request, auto r) {
        ++global;
        EXPECT_EQ(request->trade_id, 8u);
        EXPECT_EQ(r->trade_state, TradeState::CANCELED_TRADE);
        EXPECT_EQ(r->error_code, TradeErrorCode::CANCELED_TRADE);
        EXPECT_TRUE(r->option_hash.empty());
    };
    auto request = Scenario::order(8);
    request->add_callback([&](auto, auto) { ++local; });
    ASSERT_TRUE(s.api.place_trade(std::move(request)));
    ASSERT_TRUE(s.base.post_task([&] { ++completed; }, [&] { ++canceled; }));
    s.base.shutdown();
    s.base.shutdown();
    s.base.process();
    EXPECT_FALSE(s.api.place_trade(Scenario::order(18)));
    EXPECT_FALSE(s.base.post_task([&] { ++completed; }));
    EXPECT_EQ(local, 1);
    EXPECT_EQ(global, 1);
    EXPECT_EQ(canceled, 1);
    EXPECT_EQ(completed, 0);
    EXPECT_EQ(s.feed->unsubscribes, 1);
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100000);
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
}

TEST(SimulatorPlatform, ShutdownFromAnEarlierOpenStopsAtThatEventAndCancelsNewerWork) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.open_delay_ms = 25;
    config->sources[0].max_quote_age_ms = config->execution.max_quote_age_ms = 30;
    ASSERT_TRUE(s.start(std::move(config)));
    std::vector<TradeState> states;
    int completed = 0, canceled = 0;
    s.api.on_trade_result() = [&](auto, auto r) {
        states.push_back(r->trade_state);
        if (r->trade_state == TradeState::OPEN_SUCCESS) {
            EXPECT_FALSE(s.platform.advance_to(10000));
            s.base.shutdown();
            EXPECT_FALSE(s.api.place_trade(Scenario::order(9)));
            EXPECT_FALSE(s.base.post_task([&] { ++completed; }));
        }
    };
    s.feed->emit(1000, 1);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(1)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_TRUE(s.api.place_trade(Scenario::order(2)));
    ASSERT_TRUE(s.base.post_task([&] { ++completed; }, [&] { ++canceled; }));
    ASSERT_TRUE(s.platform.advance_to(5000));
    EXPECT_TRUE(s.base.is_stopped());
    EXPECT_EQ(s.platform.now_ms(), 1025);
    EXPECT_EQ(completed, 0);
    EXPECT_EQ(canceled, 1);
    EXPECT_EQ(states, (std::vector<TradeState>{TradeState::OPEN_SUCCESS,
        TradeState::CANCELED_TRADE, TradeState::CHECK_ERROR}));
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 1235);
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100000);
    EXPECT_EQ(s.feed->unsubscribes, 1);
}

TEST(SimulatorPlatform, CallbackPostedOrderWaitsForNextPassAndThrowingListenersAreIsolated) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.open_delay_ms = 10;
    config->sources[0].max_quote_age_ms = config->execution.max_quote_age_ms = 10;
    ASSERT_TRUE(s.start(std::move(config)));
    int nested = 0, global = 0, local = 0;
    auto request = Scenario::order(1);
    request->add_callback([](auto, auto) { throw std::runtime_error("local"); });
    request->add_callback([&](auto, auto) { ++local; });
    s.api.on_trade_result() = [&](auto, auto r) {
        ++global;
        if (r->trade_id == 1 && r->trade_state == TradeState::OPEN_SUCCESS) {
            EXPECT_TRUE(s.api.place_trade(Scenario::order(2)));
            EXPECT_TRUE(s.base.post_task([&] { ++nested; }));
            throw std::runtime_error("observer");
        }
    };
    s.feed->emit(1000, 7);
    ASSERT_TRUE(s.api.place_trade(std::move(request)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_TRUE(s.platform.advance_to(1500));
    EXPECT_EQ(global, 1);
    EXPECT_EQ(nested, 0);
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
    s.feed->emit(1500, 7);
    s.base.process();
    EXPECT_EQ(nested, 1);
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 1235);
    ASSERT_TRUE(s.platform.advance_to(1510));
    EXPECT_EQ(global, 2);
    s.base.shutdown();
    EXPECT_EQ(global, 4);
    EXPECT_EQ(local, 2);
    EXPECT_EQ(s.platform.callback_errors(), 3u);
}

TEST(SimulatorPlatform, MissingQuoteInvalidInputAndFiniteBudgetFailWithoutCrediting) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.max_records = 4;
    ASSERT_TRUE(s.start(std::move(config)));
    std::vector<TradeResult> results;
    s.api.on_trade_result() = [&](auto, auto r) { results.push_back(*r); };
    ASSERT_TRUE(s.api.place_trade(Scenario::order(1)));
    s.base.process();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].trade_state, TradeState::OPEN_ERROR);
    EXPECT_EQ(results[0].error_code, TradeErrorCode::NO_CONNECTION);
    auto off_grid = Scenario::order(2);
    off_grid->amount = 1.2345;
    ASSERT_TRUE(s.api.place_trade(std::move(off_grid)));
    auto foreign = Scenario::order(3);
    foreign->account_type = AccountType::REAL;
    ASSERT_TRUE(s.api.place_trade(std::move(foreign)));
    s.api.on_trade_id() = [] { return TradeId{1}; };
    ASSERT_TRUE(s.api.place_trade(Scenario::order(0)));
    EXPECT_FALSE(s.api.place_trade(Scenario::order(4)));
    s.base.process();
    ASSERT_EQ(results.size(), 4u);
    for (auto i : {1,2,3}) {
        EXPECT_EQ(results[i].trade_state, TradeState::OPEN_ERROR);
        EXPECT_EQ(results[i].error_code, TradeErrorCode::INVALID_REQUEST);
    }
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100000);
}


TEST(SimulatorPlatform, QuotedAtReceiveDeadlineAndShutdownFlushExactlyOnce) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.bounded_wait_ms = 25;
    config->execution.response_delay_ms = 500;
    ASSERT_TRUE(s.start(std::move(config)));
    std::weak_ptr<int> held;
    std::vector<TradeResult> results;
    {
        auto life = std::make_shared<int>(17);
        held = life;
        auto request = Scenario::order(12);
        request->add_callback([&, life](auto, auto result) {
            EXPECT_EQ(*life, 17);
            results.push_back(*result);
        });
        ASSERT_TRUE(s.api.place_trade(std::move(request)));
    }
    s.feed->emit(1000, 7);
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_TRUE(s.platform.advance_to(2000));
    s.feed->emit(2000, 8);
    ASSERT_TRUE(s.platform.advance_to(2025));
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100988);
    EXPECT_EQ(results.size(), 1u);
    EXPECT_FALSE(held.expired());
    s.base.shutdown();
    s.base.shutdown();
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results.back().trade_state, TradeState::WIN);
    EXPECT_EQ(results.back().close_date, 2000);
    EXPECT_TRUE(held.expired());
}

TEST(SimulatorPlatform, TeardownDoesNotReachRetiredHostOrAcceptALateSubscription) {
    int delivered = 0;
    std::weak_ptr<int> held;
    {
        Scenario s;
        ASSERT_TRUE(s.start());
        s.api.on_trade_result() = [&](auto, auto) { ++delivered; };
        auto life = std::make_shared<int>(1);
        held = life;
        auto request = Scenario::order(8);
        request->add_callback([&, life](auto, auto) { ++delivered; });
        ASSERT_TRUE(s.api.place_trade(std::move(request)));
    }
    EXPECT_TRUE(held.expired());
    EXPECT_EQ(delivered, 0);
    Scenario old;
    old.feed->defer = true;
    ASSERT_TRUE(old.start());
    ASSERT_TRUE(old.feed->pending);
    old.base.shutdown();
    Scenario next;
    ASSERT_TRUE(next.start(Scenario::config("desk", "next")));
    old.feed->complete();
    EXPECT_EQ(old.feed->unsubscribes, 1);
    EXPECT_EQ(old.router.subscription_count(), 0u);
    EXPECT_TRUE(next.base.is_connected());
    EXPECT_EQ(next.platform.account_snapshot()->balance_minor, 100000);
}

TEST(SimulatorPlatform, ConcurrentProducersShareOneTradeIdGateAndCallbacksStayOnOwner) {
    Scenario s;
    ASSERT_TRUE(s.start());
    const auto owner = std::this_thread::get_id();
    std::atomic<int> accepted{0};
    std::vector<std::thread> writers;
    for (int i = 0; i < 8; ++i) {
        writers.emplace_back([&] {
            if (s.api.place_trade(Scenario::order(501))) ++accepted;
        });
    }
    for (auto& thread : writers) thread.join();
    EXPECT_EQ(accepted.load(), 1);
    int allocated = 0, delivered = 0;
    s.api.on_trade_id() = [&] {
        ++allocated;
        EXPECT_EQ(std::this_thread::get_id(), owner);
        return (std::numeric_limits<TradeId>::max)();
    };
    s.api.on_trade_result() = [&](auto request, auto r) {
        ++delivered;
        EXPECT_EQ(request->trade_id, r->trade_id);
        EXPECT_EQ(std::this_thread::get_id(), owner);
    };
    auto producer = std::async(std::launch::async, [&] {
        EXPECT_FALSE(s.platform.advance_to(10));
        return s.api.place_trade(Scenario::order(0));
    });
    ASSERT_TRUE(producer.get());
    EXPECT_EQ(allocated, 0);
    s.feed->emit(1000, 1);
    ASSERT_TRUE(s.platform.advance_to(1000));
    EXPECT_EQ(allocated, 1);
    EXPECT_EQ(delivered, 2);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 2470);
    auto stop = std::async(std::launch::async, [&] { s.base.shutdown(); });
    stop.get();
    EXPECT_FALSE(s.api.place_trade(Scenario::order(55)));
    s.base.process();
    EXPECT_TRUE(s.base.is_stopped());
    EXPECT_EQ(delivered, 4);
}

TEST(SimulatorPlatform, DtoHeadroomAndOffGridStakeNeverLeakReservations) {
    Scenario s;
    auto config = Scenario::config();
    const auto limit = (std::int64_t{1} << 52) - 1;
    config->account.initial_balance_minor = limit + 1;
    EXPECT_FALSE(s.base.configure(std::move(config)));
    config = Scenario::config();
    config->account.initial_balance_minor = limit;
    ASSERT_TRUE(s.start(std::move(config)));
    s.feed->emit(10, 10);
    int failed = 0;
    s.api.on_trade_result() = [&](auto, auto result) {
        EXPECT_EQ(result->trade_state, TradeState::OPEN_ERROR);
        ++failed;
    };
    ASSERT_TRUE(s.api.place_trade(Scenario::order(90)));
    ASSERT_TRUE(s.platform.advance_to(10));
    EXPECT_EQ(failed, 1);
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, limit);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);
    EXPECT_EQ(s.platform.account_snapshot()->reserved_minor, 0);
}

TEST(SimulatorPlatform, TaskAndIngressBeforeEqualDueWhileEarlierEventsAreFinal) {
    Scenario s;
    ASSERT_TRUE(s.start());
    std::vector<std::pair<TradeId, TradeState>> events;
    s.api.on_trade_result() = [&](auto, auto r) { events.emplace_back(r->trade_id, r->trade_state); };
    s.feed->emit(1000, 1);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(1)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    bool ran = false;
    ASSERT_TRUE(s.base.post_task([&] {
        ran = true;
        EXPECT_EQ(s.platform.now_ms(), 2000);
        EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 1235);
        EXPECT_EQ(events.size(), 1u);
    }));
    ASSERT_TRUE(s.api.place_trade(Scenario::order(2)));
    s.feed->emit(2000, 2);
    ASSERT_TRUE(s.platform.advance_to(2000));
    EXPECT_TRUE(ran);
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[1], std::make_pair(TradeId{1}, TradeState::WIN));
    EXPECT_EQ(events[2], std::make_pair(TradeId{2}, TradeState::OPEN_SUCCESS));
    EXPECT_TRUE(s.base.post_task([&] {
        EXPECT_EQ(events.size(), 4u);
        EXPECT_EQ(s.platform.now_ms(), 4000);
    }));
    s.feed->emit(3000, 3);
    ASSERT_TRUE(s.platform.advance_to(4000));
    EXPECT_EQ(events.back(), std::make_pair(TradeId{2}, TradeState::CHECK_ERROR));
}

TEST(SimulatorPlatform, OriginalRequestDispatcherStillPropagatesExceptions) {
    auto request = Scenario::order(3);
    auto result = request->create_trade_result_unique();
    int next = 0;
    request->add_callback([](auto, auto) { throw std::runtime_error("legacy"); });
    request->add_callback([&](auto, auto) { ++next; });
    EXPECT_THROW(request->dispatch_callbacks(request, result), std::runtime_error);
    EXPECT_EQ(next, 0);
}

TEST(SimulatorPlatform, MutableAllocatorAndListenerKeepTheirStateBetweenCalls) {
    Scenario s;
    ASSERT_TRUE(s.start());
    s.api.on_trade_id() = [id = TradeId{1} << 34]() mutable { return ++id; };
    std::vector<TradeId> ids;
    s.api.on_trade_result() = [n = 0u, &ids](auto, auto result) mutable {
        EXPECT_EQ(n++, ids.size());
        ids.push_back(result->trade_id);
    };
    s.feed->emit(1000, 7);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(0)));
    ASSERT_TRUE(s.api.place_trade(Scenario::order(0)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    s.feed->emit(2000, 8);
    ASSERT_TRUE(s.platform.advance_to(2000));
    const auto first = (TradeId{1} << 34) + 1;
    EXPECT_EQ(ids, (std::vector<TradeId>{first, first + 1, first, first + 1}));
}

TEST(SimulatorPlatform, ResultSeedCannotRedirectLookupOrChangeAccountScope) {
    Scenario s;
    ASSERT_TRUE(s.start());
    TradeResult opened;
    s.api.on_trade_result() = [&](auto, auto result) { opened = *result; };
    s.feed->emit(1000, 7);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(77)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    ASSERT_EQ(opened.trade_state, TradeState::OPEN_SUCCESS);
    TradeResultQuery key;
    key.option_id = opened.option_id;
    key.option_hash = opened.option_hash;
    key.trade_id = opened.trade_id;
    int count = 0;
    const auto receive = [&](auto result) {
        ++count;
        EXPECT_EQ(result->trade_state, TradeState::OPEN_SUCCESS);
        EXPECT_EQ(result->trade_id, 77u);
    };
    for (int field = 0; field < 6; ++field) {
        SCOPED_TRACE(field);
        auto seed = opened.clone_unique();
        switch (field) {
        case 0: ++seed->trade_id; break;
        case 1: ++seed->option_id; break;
        case 2: seed->option_hash += "0"; break;
        case 3: seed->platform_type = PlatformType::INTRADE_BAR; break;
        case 4: seed->account_type = AccountType::REAL; break;
        case 5: seed->currency = CurrencyType::EUR; break;
        }
        EXPECT_FALSE(s.api.fetch_trade_result(key, std::move(seed), receive));
    }
    ASSERT_TRUE(s.api.fetch_trade_result({}, opened.clone_unique(), receive));
    s.base.process();
    EXPECT_EQ(count, 1);
}

TEST(SimulatorPlatform, AcceptedReadsAreCanceledOnceEvenWhenTheirCallbacksThrow) {
    Scenario s;
    ASSERT_TRUE(s.start());
    int reads = 0;
    TradeResultQuery key;
    key.option_hash = "unknown";
    ASSERT_TRUE(s.api.fetch_trade_result(key, {}, [&](auto result) {
        ++reads;
        EXPECT_EQ(result->trade_state, TradeState::CHECK_ERROR);
        EXPECT_EQ(result->error_code, TradeErrorCode::CLIENT_FORCED_CLOSE);
        throw std::runtime_error("canceled read");
    }));
    ASSERT_TRUE(s.api.fetch_trade_history([&](auto result) {
        ++reads;
        EXPECT_FALSE(result.success);
        EXPECT_TRUE(result.records.empty());
        s.base.shutdown();
    }));
    s.base.shutdown();
    s.base.shutdown();
    EXPECT_EQ(reads, 2);
    EXPECT_EQ(s.platform.callback_errors(), 1u);
    EXPECT_FALSE(s.api.fetch_trade_history([](auto) {}));
    EXPECT_FALSE(s.api.fetch_trade_result(key, {}, [](auto) {}));
}

TEST(SimulatorPlatform, IngressOverflowAtTDoesNotCorruptAnEarlierSettlement) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.max_quote_age_ms = config->sources[0].max_quote_age_ms = 1000;
    ASSERT_TRUE(s.start(std::move(config)));
    std::vector<TradeState> states;
    s.api.on_trade_result() = [&](auto, auto result) { states.push_back(result->trade_state); };
    s.feed->emit(1000, 7);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(1)));
    ASSERT_TRUE(s.platform.advance_to(1000));
    for (int i = 0; i < 4097; ++i) s.feed->emit(2001, 8);
    ASSERT_TRUE(s.api.place_trade(Scenario::order(2)));
    ASSERT_TRUE(s.platform.advance_to(2001));
    EXPECT_EQ(states, (std::vector<TradeState>{
        TradeState::OPEN_SUCCESS, TradeState::STANDOFF, TradeState::OPEN_ERROR}));
    EXPECT_EQ(s.platform.account_snapshot()->balance_minor, 100000);
    EXPECT_EQ(s.platform.account_snapshot()->exposure_minor, 0);
}

TEST(SimulatorPlatform, TimedHistoryPreservesLocalCommentAndUsesFirstPositiveTimestamp) {
    Scenario s;
    auto config = Scenario::config();
    config->execution.open_delay_ms = 5;
    ASSERT_TRUE(s.start(std::move(config)));
    auto request = Scenario::order(5);
    request->comment = "local";
    ASSERT_TRUE(s.api.place_trade(std::move(request)));
    s.base.process();
    s.feed->emit(5, 1);
    ASSERT_TRUE(s.platform.advance_to(5));
    s.feed->emit(1005, 1);
    ASSERT_TRUE(s.platform.advance_to(1005));
    TradeHistoryRequest window;
    window.time_field = TradeRecordTimeField::AUTO;
    window.start_ms = window.stop_ms = 5;
    window.comment = "fallback";
    int calls = 0;
    ASSERT_TRUE(s.api.fetch_trade_history(window, [&](auto result) {
        ++calls;
        ASSERT_TRUE(result.success);
        ASSERT_EQ(result.records.size(), 1u);
        EXPECT_EQ(result.records.front().comment, "local");
        EXPECT_EQ(result.records.front().trade_state, TradeState::STANDOFF);
    }));
    s.base.process();
    EXPECT_EQ(calls, 1);
}
} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
