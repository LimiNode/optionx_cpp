#include <optionx_cpp/simulator_market_data.hpp>
#include <gtest/gtest.h>
#include <limits>
#include <thread>

using namespace optionx;
using namespace optionx::platforms;
namespace md = optionx::market_data;
namespace {
class Provider : public md::BaseMarketDataProvider {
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
SimulatorPolicySnapshot policy() {
    SimulatorPolicy value;
    value.symbols["EURUSD"] = {}; value.symbols["GBPUSD"] = {};
    value.defaults.available = true;
    value.defaults.payout = 0.75; value.defaults.min_stake_minor = 1;
    value.defaults.max_stake_minor = 10000; value.allowed_expiry = {60, 60};
    const auto snapshot = SimulatorPolicySnapshot::create(value);
    if (!snapshot) throw std::invalid_argument("test simulator policy");
    return *snapshot;
}
class MarketFeed : public testing::Test {
protected:
    std::int64_t now = 0;
    std::shared_ptr<Provider> provider = std::make_shared<Provider>();
    md::MarketDataRouter router;
    std::shared_ptr<SimulatorQuoteBook> book = std::make_shared<SimulatorQuoteBook>();
    std::unique_ptr<SimulatorMarketDataBinding> binding;
    void SetUp() override { ASSERT_TRUE(router.register_provider(md::MarketDataProviderId{1}, *provider)); }
    void bind(SimulatorPriceSide side = SimulatorPriceSide::REFERENCE, std::int64_t age = 0,
              std::uint32_t digits = 2) {
        binding = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
            SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD", side, digits, age},
            [this] { return now; });
    }
    void ready() { provider->status(md::MarketDataStreamStatus::READY); }
    SimulatorCore core(std::int64_t age = 0, std::int64_t delay = 0) {
        return SimulatorCore({"paper", CurrencyType::USD, 2, 100000}, {delay, 0, age, 16}, policy(), book->selector());
    }
    void TearDown() override { binding.reset(); router.shutdown(); }
};
TEST_F(MarketFeed, SubscribedIsNotReadyAndReadinessAloneIsNotAPrice) {
    bind(); EXPECT_TRUE(binding->subscription().valid());
    provider->emit(0, 100);
    EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::NOT_READY);
    ready(); EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::MISSING);
    provider->emit(0, 100);
    const auto quote = book->select("EURUSD", 0);
    ASSERT_TRUE(quote.quote); EXPECT_EQ(quote.quote->price_units, 10000);
    EXPECT_EQ(quote.quote->provider_key, 1u); EXPECT_EQ(quote.quote->provider_instance, provider->provider_id());
    EXPECT_EQ(quote.quote->source_generation, binding->generation());
    EXPECT_EQ(quote.quote->provider_received_ms, 777u); EXPECT_EQ(quote.quote->received_ms, 0);
}
TEST_F(MarketFeed, RouterTicksDriveIntegerSettlementWithoutFixtureLookAhead) {
    bind(); ready(); provider->emit(0, 100);
    auto simulator = core(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    ASSERT_TRUE(simulator.process()); EXPECT_EQ(simulator.account().exposure_minor, 1000);
    now = 60000; provider->emit(60000, 101); ASSERT_TRUE(simulator.advance_to(now));
    const auto result = simulator.query(id); ASSERT_TRUE(result);
    EXPECT_EQ(result->outcome, TradeState::WIN); EXPECT_EQ(result->net_profit_minor, 750);
    EXPECT_EQ(simulator.account().balance_minor, 100750); EXPECT_EQ(simulator.account().exposure_minor, 0);
    EXPECT_EQ(result->open_quote->source_generation, binding->generation());
    EXPECT_EQ(result->close_quote->received_ms, 60000);
}
TEST_F(MarketFeed, LateConflictingTicksCannotSettleOrNotifyTwice) {
    bind(); ready(); provider->emit(0, 100);
    auto simulator = core(); int callbacks = 0;
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60},
        [&](const SimulatorTrade&) { ++callbacks; });
    ASSERT_TRUE(simulator.process()); now = 60000; provider->emit(60000, 101);
    ASSERT_TRUE(simulator.advance_to(now));
    now = 60001; provider->emit(60000, 99); provider->emit(60000, 99);
    ASSERT_TRUE(simulator.advance_to(now)); ASSERT_TRUE(simulator.process());
    const auto result = simulator.query(id); ASSERT_TRUE(result);
    EXPECT_EQ(result->outcome, TradeState::WIN); EXPECT_EQ(result->net_profit_minor, 750);
    EXPECT_EQ(result->close_quote->price_units, 10100); EXPECT_EQ(result->settlement_ms, 60000);
    EXPECT_EQ(simulator.account().balance_minor, 100750); EXPECT_EQ(callbacks, 1);
}
TEST_F(MarketFeed, LatePreExpiryTickCannotRewriteUnresolvedResult) {
    bind(); ready(); provider->emit(0, 100);
    auto simulator = core(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    simulator.process(); now = 60000; simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    now = 60001; provider->emit(59999, 101); simulator.advance_to(now);
    EXPECT_EQ(book->select("EURUSD", 60000).availability, SimulatorQuoteAvailability::STALE);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_FALSE(simulator.query(id)->net_profit_minor); EXPECT_EQ(simulator.account().exposure_minor, 1000);
}
TEST_F(MarketFeed, DisconnectRevokesCachedQuotesAndReconnectNeedsANewObservation) {
    bind(SimulatorPriceSide::REFERENCE, 1000); ready(); provider->emit(0, 100);
    now = 1; provider->status(md::MarketDataStreamStatus::DISCONNECTED);
    EXPECT_EQ(book->select("EURUSD", 1).availability, SimulatorQuoteAvailability::NOT_READY);
    now = 2; ready(); EXPECT_EQ(book->select("EURUSD", 2).availability, SimulatorQuoteAvailability::MISSING);
    provider->emit(2, 101); EXPECT_TRUE(book->select("EURUSD", 2).quote);
    EXPECT_EQ(book->select("EURUSD", 0).quote->price_units, 10000);
}
TEST_F(MarketFeed, MissingOrFutureOpeningQuoteFailsWithoutReservingForever) {
    bind(); ready(); provider->emit(10, 100);
    auto simulator = core(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    simulator.process(); EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::FAILED_OPEN);
    EXPECT_EQ(simulator.account().reserved_minor, 0); EXPECT_EQ(simulator.account().exposure_minor, 0);
}
TEST_F(MarketFeed, DuplicateAndOutOfOrderPricesNeverRegressLatestSourceTime) {
    bind(SimulatorPriceSide::REFERENCE, 100); ready(); now = 20;
    provider->emit(20, 102); provider->emit(10, 101); provider->emit(20, 102);
    EXPECT_EQ(book->select("EURUSD", 20).quote->price_units, 10200);
    EXPECT_FALSE(book->select("EURUSD", 19).quote); // All were actually received at 20.
    provider->emit(20, 103);
    const auto changed = book->select("EURUSD", 20);
    ASSERT_TRUE(changed.quote);
    EXPECT_EQ(changed.quote->price_units, 10300);
}
TEST_F(MarketFeed, SameTimestampUsesLatestObservationAfterPriceReturns) {
    bind(SimulatorPriceSide::REFERENCE, 100); ready();
    now = 100; provider->emit(100, 100);
    EXPECT_EQ(book->select("EURUSD", 100).quote->price_units, 10000);
    now = 101; provider->emit(100, 101);
    EXPECT_EQ(book->select("EURUSD", 101).quote->price_units, 10100);
    now = 102; provider->emit(100, 100);
    EXPECT_EQ(book->select("EURUSD", 102).quote->price_units, 10000);

    now = 103; provider->emit(100, 100);
    EXPECT_EQ(book->select("EURUSD", 103).quote->price_units, 10000);
}
TEST_F(MarketFeed, SameTimestampReturnDeterminesSettlementOutcome) {
    bind(SimulatorPriceSide::REFERENCE, 100); ready(); provider->emit(0, 100);
    auto simulator = core(100);
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    ASSERT_TRUE(simulator.process());

    now = 59998; provider->emit(59990, 101);
    now = 59999; provider->emit(59990, 99);
    now = 60000; provider->emit(59990, 101);
    ASSERT_TRUE(simulator.advance_to(60000));

    const auto result = simulator.query(id); ASSERT_TRUE(result);
    EXPECT_EQ(result->phase, SimulatorTradePhase::SETTLED);
    EXPECT_EQ(result->outcome, TradeState::WIN);
    ASSERT_TRUE(result->close_quote);
    EXPECT_EQ(result->close_quote->price_units, 10100);
    EXPECT_EQ(simulator.account().balance_minor, 100750);
}
TEST(SimulatorQuoteBookTest, DeduplicationUsesLastValuePerTimestampAndReadyEpoch) {
    auto book = std::make_shared<SimulatorQuoteBook>(32, 1);
    const auto generation = book->bind("EURUSD", 100);
    book->accept(generation, true);
    ASSERT_TRUE(book->status(generation, true, 100));
    auto observe = [&](std::int64_t source, std::int64_t receive, std::int64_t price) {
        SimulatorTick tick{"EURUSD", source, price}; tick.received_ms = receive;
        return book->observe(generation, std::move(tick));
    };
    auto at = [&](std::int64_t time, std::int64_t price, std::size_t observation) {
        const auto result = book->select("EURUSD", time);
        ASSERT_TRUE(result.quote);
        EXPECT_EQ(result.quote->price_units, price);
        EXPECT_EQ(result.quote->observation_id, observation);
    };
    ASSERT_TRUE(observe(100, 100, 10000)); at(100, 10000, 2);
    ASSERT_TRUE(observe(100, 101, 10000)); at(101, 10000, 2); // A -> A
    ASSERT_TRUE(observe(100, 102, 10100)); at(102, 10100, 3);
    ASSERT_TRUE(observe(100, 103, 10100)); at(103, 10100, 3); // A -> B -> B
    ASSERT_TRUE(observe(99, 104, 9000)); at(104, 10100, 3); // Older source arrives later.
    ASSERT_TRUE(observe(100, 104, 10000)); at(104, 10000, 5); // A -> B -> A
    ASSERT_TRUE(observe(99, 104, 8000)); at(104, 10000, 5);
    ASSERT_TRUE(observe(100, 104, 10200)); at(104, 10200, 7); // Same receive time.
    at(102, 10100, 3); // Later receives cannot repaint an earlier as-of query.
    ASSERT_TRUE(book->status(generation, false, 105));
    ASSERT_TRUE(book->status(generation, true, 106));
    ASSERT_TRUE(observe(100, 107, 10200)); at(107, 10200, 10); // New READY epoch.
}
TEST_F(MarketFeed, PricesHaveAnExplicitSideAndFixedScale) {
    for (const auto side : {SimulatorPriceSide::BID, SimulatorPriceSide::ASK,
                           SimulatorPriceSide::MID, SimulatorPriceSide::REFERENCE}) {
        bind(side); ready(); provider->emit(0, 100);
        EXPECT_EQ(book->select("EURUSD", 0).quote->price_units,
            side == SimulatorPriceSide::BID ? 9900 : side == SimulatorPriceSide::ASK ? 10100 : 10000);
        binding.reset();
    }
}
TEST_F(MarketFeed, EqualDecimalMidpointsSettleAsStandoffWhenSpreadChanges) {
    bind(SimulatorPriceSide::MID, 0, 5);
    ready();
    provider->emit_pair(0, 1.10005, 1.10008, 5);
    auto simulator = core();
    const auto id = simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    ASSERT_TRUE(id);
    ASSERT_TRUE(simulator.process());
    now = 60'000;
    provider->emit_pair(now, 1.10006, 1.10007, 5);
    ASSERT_TRUE(simulator.advance_to(now));
    const auto trade = simulator.query(*id);
    ASSERT_TRUE(trade);
    ASSERT_TRUE(trade->open_quote);
    ASSERT_TRUE(trade->close_quote);
    EXPECT_EQ(trade->open_quote->price_units, 110007);
    EXPECT_EQ(trade->close_quote->price_units, 110007);
    EXPECT_EQ(trade->outcome, TradeState::STANDOFF);
    EXPECT_EQ(trade->net_profit_minor, 0);
    EXPECT_EQ(simulator.account().balance_minor, 100000);
    EXPECT_EQ(simulator.account().exposure_minor, 0);
}
TEST_F(MarketFeed, MidpointRecoversDecimalUnitsNearTheExactGridLimit) {
    bind(SimulatorPriceSide::MID, 0, 8);
    ready();
    // The upper price round-trips from its units, but scaling it gives units + 0.5.
    provider->emit_pair(0, 45035996.27370490, 45035996.27370492, 8);
    const auto quote = book->select("EURUSD", 0);
    ASSERT_TRUE(quote.quote);
    EXPECT_EQ(quote.quote->price_units, 4'503'599'627'370'491LL);
}
TEST_F(MarketFeed, MidpointRoundsOnceForOffGridSides) {
    bind(SimulatorPriceSide::MID);
    ready();
    provider->emit_pair(0, 1.001, 1.006, 2);
    const auto quote = book->select("EURUSD", 0);
    ASSERT_TRUE(quote.quote);
    EXPECT_EQ(quote.quote->price_units, 100);
}
TEST_F(MarketFeed, MidpointRejectsInvalidSidesAndOutOfRangePrices) {
    bind(SimulatorPriceSide::MID);
    ready();
    const auto inf = std::numeric_limits<double>::infinity();
    provider->emit_pair(0, 0, 1, 2);
    provider->emit_pair(0, -1, 2, 2);
    provider->emit_pair(0, 2, 1, 2);
    provider->emit_pair(0, 1, inf, 2);
    provider->emit_pair(0, std::numeric_limits<double>::quiet_NaN(), 1, 2);
    provider->emit_pair(0, 1e18, 1e18, 2);
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    provider->emit_pair(0, 1.01, 1.03, 2);
    const auto quote = book->select("EURUSD", 0);
    ASSERT_TRUE(quote.quote);
    EXPECT_EQ(quote.quote->price_units, 102);
}
TEST_F(MarketFeed, MidpointIsSpreadIndependentAtEachSupportedScale) {
    double factor = 1;
    for (std::uint32_t digits = 0; digits <= 8; ++digits, factor *= 10) {
        bind(SimulatorPriceSide::MID, 0, digits);
        ready();
        for (int gap = 0; gap < 4; ++gap) {
            ++now;
            provider->emit_pair(now, (110006 - gap) / factor, (110007 + gap) / factor, digits);
            const auto quote = book->select("EURUSD", now);
            ASSERT_TRUE(quote.quote);
            EXPECT_EQ(quote.quote->price_units, 110007) << digits << " " << gap;
        }
        binding.reset();
    }
}
TEST_F(MarketFeed, InvalidPricesAreIgnoredAndScaleMismatchFailsClosed) {
    bind(); ready();
    provider->emit(0, (std::numeric_limits<double>::quiet_NaN)());
    provider->emit(0, (std::numeric_limits<double>::max)());
    provider->emit(0, -1);
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    provider->emit(0, 100, 3);
    EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::BLOCKED);
}
TEST_F(MarketFeed, RouterNormalizesProviderLiveFlagsBeforeDelivery) {
    bind(); ready();
    provider->emit(0, 100, 2, static_cast<std::uint32_t>(MarketDataFlags::HISTORICAL));
    // A provider live callback is live evidence under the existing Router contract.
    const auto quote = book->select("EURUSD", 0).quote;
    ASSERT_TRUE(quote); EXPECT_EQ(quote->price_units, 10000);
}
TEST_F(MarketFeed, RebindingCannotSettleAnOpenedTradeAgainstAnotherGeneration) {
    bind(); ready(); provider->emit(0, 100);
    auto simulator = core(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    ASSERT_TRUE(simulator.process()); binding.reset(); bind(); ready();
    now = 60000; provider->emit(60000, 101); ASSERT_TRUE(simulator.advance_to(now));
    const auto result = simulator.query(id); ASSERT_TRUE(result);
    EXPECT_EQ(result->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(result->unresolved_reason, SimulatorUnresolvedReason::INCOMPATIBLE_SOURCE);
    EXPECT_FALSE(result->net_profit_minor); EXPECT_EQ(simulator.account().exposure_minor, 1000);
}
TEST_F(MarketFeed, MultipleProvidersAreIsolatedAndDoNotImplicitlyFallback) {
    bind(); ready(); provider->emit(0, 100);
    auto other = std::make_shared<Provider>(); ASSERT_TRUE(router.register_provider(md::MarketDataProviderId{2}, *other));
    {
        SimulatorMarketDataBinding second(router, other, book,
            {md::MarketDataProviderId{2}, "GBP.raw", "GBPUSD", SimulatorPriceSide::REFERENCE, 2, 0}, [this] { return now; });
        other->status(md::MarketDataStreamStatus::READY); other->emit(0, 200);
        EXPECT_EQ(book->select("GBPUSD", 0).quote->provider_key, 2u);
        provider->status(md::MarketDataStreamStatus::DISCONNECTED);
        EXPECT_FALSE(book->select("EURUSD", 0).quote);
        EXPECT_TRUE(book->select("GBPUSD", 0).quote);
    }
    router.unregister_provider(md::MarketDataProviderId{2});
}
TEST_F(MarketFeed, DelayedAcceptanceAndShutdownUseExistingRouterOwnership) {
    provider->defer = true; bind(); EXPECT_FALSE(binding->subscription().valid());
    provider->complete(); EXPECT_TRUE(binding->subscription().valid());
    ready(); provider->emit(0, 100); EXPECT_TRUE(book->select("EURUSD", 0).quote);
    const auto callback = provider->on_tick_data();
    binding.reset(); EXPECT_EQ(provider->unsubscribes, 1);
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    auto late = std::make_unique<md::TickDataBatch>(); late->subscription = provider->handle;
    callback(std::move(late)); EXPECT_FALSE(book->select("EURUSD", 0).quote);
}
TEST_F(MarketFeed, PendingAcceptanceAfterBindingDestructionOnlyCleansUpRouterRoute) {
    provider->defer = true; bind(); const auto old = binding->generation();
    binding.reset(); provider->complete();
    EXPECT_EQ(provider->unsubscribes, 1);
    EXPECT_FALSE(book->status(old, true, 0));
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    EXPECT_EQ(router.subscription_count(), 0u);
}
TEST_F(MarketFeed, RetainedStatusDeliveryCannotCallAClockAfterBindingTeardown) {
    std::unique_ptr<SimulatorMarketDataBinding> first, second;
    int clocks = 0;
    int samples = 0;
    bool armed = false;
    first = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
        SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD"},
        [&] { ++samples; if (armed) { armed = false; ++clocks; second.reset(); } return now; });
    second = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
        SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "GBPUSD"},
        [&] { ++samples; if (armed) { armed = false; ++clocks; first.reset(); } return now; });
    md::MarketDataStatusUpdate update;
    update.provider_id = provider->provider_id(); update.type = md::MarketDataType::TICKS;
    update.symbol = "EURUSD.raw"; update.status = md::MarketDataStreamStatus::READY;
    // Router retains both subscribers before invoking the first delivery.
    const auto before_delivery = samples;
    armed = true;
    provider->on_market_data_status()(std::move(update));
    EXPECT_EQ(clocks, 1);
    // One delivery sample and one legitimate teardown sample, no disabled delivery.
    EXPECT_EQ(samples - before_delivery, 2);
    EXPECT_TRUE(static_cast<bool>(first) != static_cast<bool>(second));
    first.reset(); second.reset();
}
TEST_F(MarketFeed, RebindingAllocatesNewGenerationAndOldGenerationCannotFeedIt) {
    bind(); const auto old = binding->generation(); ready(); provider->emit(0, 100);
    binding.reset(); bind(); EXPECT_GT(binding->generation(), old);
    EXPECT_FALSE(book->status(old, true, 0));
    SimulatorTick stale{"EURUSD", 0, 123}; stale.received_ms = 0;
    EXPECT_FALSE(book->observe(old, stale));
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    ready(); provider->emit(0, 200); EXPECT_EQ(book->select("EURUSD", 0).quote->price_units, 20000);
}
TEST_F(MarketFeed, BindingDestructionPreservesOpenedUnresolvedRisk) {
    bind(); ready(); provider->emit(0, 100);
    auto simulator = core(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    simulator.process(); binding.reset(); simulator.advance_to(60000);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.account().exposure_minor, 1000);
}
TEST_F(MarketFeed, InvalidProviderKeyAndDuplicateSymbolAreRejectedBeforeNewRoute) {
    EXPECT_THROW(SimulatorMarketDataBinding(router, provider, book,
        {md::MarketDataProviderId{2}, "EURUSD.raw", "EURUSD", SimulatorPriceSide::REFERENCE, 2, 0}, [this] { return now; }), std::invalid_argument);
    bind(); EXPECT_THROW(bind(), std::invalid_argument);
    EXPECT_EQ(router.subscription_count(), 1u);
}
TEST(SimulatorQuoteBookTest, BoundsClockRegressionAndWrongThreadFailClosed) {
    for (const int scenario : {0, 1, 2}) {
        auto book = std::make_shared<SimulatorQuoteBook>(2, 1);
        const auto generation = book->bind("EURUSD", 10); book->accept(generation, true);
        EXPECT_EQ(book->bind("GBPUSD", 10), 0u);
        ASSERT_TRUE(book->status(generation, true, 10));
        if (scenario == 0) { book->status(generation, false, 11); book->status(generation, true, 12); }
        if (scenario == 1) book->status(generation, false, 9);
        if (scenario == 2) { std::thread worker([&] { book->select("EURUSD", 10); }); worker.join(); }
        EXPECT_EQ(book->select("EURUSD", 12).availability, SimulatorQuoteAvailability::BLOCKED);
    }
}
TEST(SimulatorQuoteBookTest, SelectorDoesNotKeepDestroyedOwnerAlive) {
    auto book = std::make_shared<SimulatorQuoteBook>(); auto select = book->selector();
    const std::weak_ptr<SimulatorQuoteBook> weak = book; book.reset();
    EXPECT_TRUE(weak.expired()); EXPECT_FALSE(select("EURUSD", 0));
}
TEST(SimulatorQuoteBookTest, ClosingRequiresCompatiblePriceSemanticsEvenForCustomSelectors) {
    for (int scenario = 0; scenario < 10; ++scenario) {
        auto selector = [scenario](const std::string& symbol, std::int64_t when) {
            SimulatorTick quote{symbol, when, when == 0 ? 100 : 101};
            if (when != 0) {
                if (scenario == 0) quote.provider_key = 1;
                if (scenario == 1) quote.provider_instance = 1;
                if (scenario == 2) quote.source_generation = 1;
                if (scenario == 3) quote.price_decimals = 1;
                if (scenario == 4) quote.price_side = SimulatorPriceSide::BID;
                if (scenario == 5) quote.provider_symbol = "another.raw";
                if (scenario == 6) quote.ready_epoch = 1;
                if (scenario == 7) quote.source_key = "another-source";
                if (scenario == 8) quote.subscription_identity = "another-subscription";
                if (scenario == 9) quote.compatibility_profile = "another-profile";
            }
            return std::optional<SimulatorTick>{quote};
        };
        SimulatorCore simulator({"paper", CurrencyType::USD, 2, 100000}, {}, policy(), selector);
        const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
        ASSERT_TRUE(simulator.advance_to(60000));
        EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
        EXPECT_EQ(simulator.query(id)->unresolved_reason, SimulatorUnresolvedReason::INCOMPATIBLE_SOURCE);
        EXPECT_EQ(simulator.account().exposure_minor, 1000);
    }
}

class MultiFeed : public MarketFeed {
protected:
    std::shared_ptr<Provider> alternate = std::make_shared<Provider>();
    std::unique_ptr<SimulatorMarketDataBinding> secondary;
    SimulatorSourcePlanEntry primary{1, "EURUSD.raw", SimulatorPriceSide::REFERENCE, 2, 10};
    SimulatorSourcePlanEntry backup{2, "EURUSD.alt", SimulatorPriceSide::REFERENCE, 2, 20};
    void SetUp() override {
        MarketFeed::SetUp();
        ASSERT_TRUE(router.register_provider(md::MarketDataProviderId{2}, *alternate));
    }
    void plan(SimulatorSourcePolicy policy = SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE) {
        ASSERT_TRUE(book->configure_sources("EURUSD", {backup, primary}, policy));
        secondary = make_binding(alternate, backup);
        binding = make_binding(provider, primary);
    }
    std::unique_ptr<SimulatorMarketDataBinding> make_binding(const std::shared_ptr<Provider>& p,
                                                            const SimulatorSourcePlanEntry& e) {
        SimulatorMarketDataConfig config{md::MarketDataProviderId{e.provider_key}, e.provider_symbol,
            "EURUSD", e.side, e.price_decimals, 100};
        config.source_priority = e.priority;
        return std::make_unique<SimulatorMarketDataBinding>(router, p, book, config, [this] { return now; });
    }
    void quotes() {
        ready(); alternate->status(md::MarketDataStreamStatus::READY);
        provider->emit(0, 100); alternate->emit(0, 200);
    }
    SimulatorCore waiting(std::int64_t wait = 0) {
        return SimulatorCore({"paper", CurrencyType::USD, 2, 100000}, {0, 0, 100, 16, wait},
            policy(), book->asof_selector());
    }
    void TearDown() override {
        secondary.reset(); binding.reset(); router.shutdown();
    }
};

nlohmann::json lifecycle_run(bool stepwise, std::int64_t detach_at, bool rebind,
                             bool disconnect = true, bool finalize_before_equal_detach = false) {
    std::int64_t now = 0;
    auto provider = std::make_shared<Provider>();
    md::MarketDataRouter router;
    auto book = std::make_shared<SimulatorQuoteBook>();
    EXPECT_TRUE(router.register_provider(md::MarketDataProviderId{1}, *provider));
    const SimulatorSourcePlanEntry source{1, "EURUSD.raw", SimulatorPriceSide::REFERENCE, 2, 10};
    EXPECT_TRUE(book->configure_sources("EURUSD", {source}));
    SimulatorMarketDataConfig config{md::MarketDataProviderId{1}, source.provider_symbol,
        "EURUSD", source.side, source.price_decimals, 100};
    config.source_priority = source.priority;
    auto make = [&] { return std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
        config, [&] { return now; }); };
    auto binding = make();
    const auto old_generation = binding->generation();
    provider->status(md::MarketDataStreamStatus::READY); provider->emit(0, 100);
    SimulatorCore core({"paper", CurrencyType::USD, 2, 100000}, {0, 0, 100, 16, 100},
        policy(), book->asof_selector());
    int callbacks = 0;
    const auto id = *core.enqueue({"EURUSD", OrderType::BUY, 1000, 60}, [&](const SimulatorTrade&) { ++callbacks; });
    EXPECT_TRUE(core.process());
    now = 60050; provider->emit(59999, 101);
    if (stepwise) EXPECT_TRUE(core.advance_to(60000));
    if (stepwise && (detach_at > 60100 || finalize_before_equal_detach)) EXPECT_TRUE(core.advance_to(60100));
    now = detach_at;
    if (disconnect) provider->status(md::MarketDataStreamStatus::DISCONNECTED);
    binding.reset();
    EXPECT_FALSE(book->status(old_generation, true, now));
    if (rebind) {
        binding = make();
        provider->status(md::MarketDataStreamStatus::READY); provider->emit(60000, 99);
        EXPECT_GT(binding->generation(), old_generation);
    }
    EXPECT_TRUE(core.advance_to(60250));
    const auto result = *core.query(id);
    nlohmann::json close = nullptr;
    if (result.close_quote) {
        const auto& q = *result.close_quote;
        close = {{"source", q.source_key}, {"generation", q.source_generation}, {"epoch", q.ready_epoch},
                 {"price", q.price_units}, {"source_ms", q.timestamp_ms}, {"receive_ms", q.received_ms}};
    }
    const auto& opening = *result.open_quote;
    nlohmann::json output{{"phase", static_cast<int>(result.phase)}, {"outcome", static_cast<int>(result.outcome)},
        {"open_source", opening.source_key}, {"open_generation", opening.source_generation},
        {"open_epoch", opening.ready_epoch}, {"close", close}, {"exposure", core.account().exposure_minor},
        {"balance", core.account().balance_minor}, {"final", *result.finalization_ms},
        {"callback_ms", *result.callback_ms}, {"callbacks", callbacks}};
    output["profit"] = result.net_profit_minor ? nlohmann::json(*result.net_profit_minor) : nlohmann::json(nullptr);
    binding.reset(); router.shutdown();
    return output;
}
TEST(SimulatorLifecycleTest, LateDetachAndRebindCannotRewriteEarlierDeadlineInCoarseAdvance) {
    for (bool rebind : {false, true}) for (bool disconnect : {false, true}) {
        const auto stepped = lifecycle_run(true, 60200, rebind, disconnect);
        const auto coarse = lifecycle_run(false, 60200, rebind, disconnect);
        EXPECT_EQ(stepped, coarse);
        EXPECT_EQ(coarse.at("phase"), static_cast<int>(SimulatorTradePhase::SETTLED));
        EXPECT_EQ(coarse.at("profit"), 750); EXPECT_EQ(coarse.at("exposure"), 0);
        ASSERT_FALSE(coarse.at("close").is_null());
        EXPECT_EQ(coarse.at("close").at("price"), 10100);
        EXPECT_EQ(coarse.at("final"), 60100); EXPECT_EQ(coarse.at("callbacks"), 1);
    }
}
TEST(SimulatorLifecycleTest, DetachAndRebindBeforeDeadlineRemainUnresolvedWithStickySource) {
    for (bool rebind : {false, true}) {
        const auto stepped = lifecycle_run(true, 60080, rebind);
        const auto coarse = lifecycle_run(false, 60080, rebind);
        EXPECT_EQ(stepped, coarse);
        EXPECT_EQ(coarse.at("phase"), static_cast<int>(SimulatorTradePhase::UNRESOLVED));
        EXPECT_TRUE(coarse.at("profit").is_null()); EXPECT_EQ(coarse.at("exposure"), 1000);
        EXPECT_EQ(coarse.at("final"), 60100); EXPECT_EQ(coarse.at("callbacks"), 1);
    }
}
TEST(SimulatorLifecycleTest, EqualTimestampDetachUsesExplicitObservationBeforeAdvanceOrder) {
    for (bool rebind : {false, true}) {
        const auto observed_first = lifecycle_run(false, 60100, rebind);
        EXPECT_EQ(observed_first, lifecycle_run(true, 60100, rebind));
        EXPECT_EQ(observed_first.at("phase"), static_cast<int>(SimulatorTradePhase::UNRESOLVED));
        const auto finalized_first = lifecycle_run(true, 60100, rebind, true, true);
        EXPECT_EQ(finalized_first.at("phase"), static_cast<int>(SimulatorTradePhase::SETTLED));
        EXPECT_EQ(finalized_first.at("profit"), 750); EXPECT_EQ(finalized_first.at("callbacks"), 1);
    }
}
TEST_F(MultiFeed, HistoricalOpeningSelectionUsesGenerationAndSourceAvailableAtCutoff) {
    plan(); quotes();
    const auto old = *book->select("EURUSD", 0).quote;
    now = 10; binding.reset();
    now = 20; binding = make_binding(provider, primary); ready(); provider->emit(20, 103);
    const auto historical = book->select("EURUSD", 0);
    ASSERT_TRUE(historical.quote); EXPECT_EQ(historical.quote->source_generation, old.source_generation);
    EXPECT_EQ(historical.quote->source_key, primary.source_key());
    EXPECT_EQ(book->select("EURUSD", 15).quote->source_key, backup.source_key());
    EXPECT_EQ(book->select("EURUSD", 20).quote->source_generation, binding->generation());
}
TEST_F(MarketFeed, LegacyOpeningSelectionRetainsItsHistoricalGenerationAfterTimedRebind) {
    bind(SimulatorPriceSide::REFERENCE, 100); ready(); provider->emit(0, 100);
    const auto old = binding->generation();
    now = 10; binding.reset(); now = 20; bind(SimulatorPriceSide::REFERENCE, 100); ready(); provider->emit(20, 103);
    const auto historical = book->select("EURUSD", 0);
    ASSERT_TRUE(historical.quote); EXPECT_EQ(historical.quote->source_generation, old);
    EXPECT_FALSE(book->select("EURUSD", 15).quote);
    EXPECT_EQ(book->select("EURUSD", 20).quote->source_generation, binding->generation());
}
TEST_F(MarketFeed, TimedShutdownFencesGenerationBeforeReentrantClockAndRetainedCallbacks) {
    bool shutting_down = false;
    int calls = 0;
    std::uint64_t generation = 0;
    binding = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
        SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD", SimulatorPriceSide::REFERENCE, 2, 100},
        [&] {
            ++calls;
            if (shutting_down) {
                EXPECT_FALSE(book->status(generation, true, now));
                if (binding) binding->shutdown();
            }
            return now;
        });
    generation = binding->generation(); ready(); provider->emit(0, 100);
    now = 10; shutting_down = true; binding->shutdown();
    const auto after_shutdown = calls;
    binding->shutdown(); binding.reset();
    provider->status(md::MarketDataStreamStatus::READY); provider->emit(10, 200);
    EXPECT_EQ(calls, after_shutdown);
    EXPECT_TRUE(book->select("EURUSD", 0).quote);
    EXPECT_FALSE(book->select("EURUSD", 10).quote);
}
TEST_F(MarketFeed, InvalidTeardownClockFailsClosedWithoutAdmittingOldGeneration) {
    for (bool throws : {false, true}) {
        book = std::make_shared<SimulatorQuoteBook>();
        bool teardown = false;
        binding = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
            SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD", SimulatorPriceSide::REFERENCE, 2, 100},
            [&]() -> std::int64_t {
                if (teardown && throws) throw std::runtime_error("test clock failure");
                return teardown ? -1 : 0;
            });
        ready(); provider->emit(0, 100);
        const auto old = binding->generation();
        teardown = true; binding->shutdown(); binding.reset();
        EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::BLOCKED);
        EXPECT_FALSE(book->status(old, true, 0));
    }
}
TEST_F(MultiFeed, ExplicitPriorityWinsIndependentlyOfBindingOrderAndPrice) {
    plan(); quotes();
    const auto selected = book->select("EURUSD", 0).quote;
    ASSERT_TRUE(selected); EXPECT_EQ(selected->provider_key, 1u);
    EXPECT_EQ(selected->source_key, primary.source_key());
    EXPECT_EQ(selected->provider_symbol, primary.provider_symbol);
    EXPECT_FALSE(selected->subscription_identity.empty()); EXPECT_EQ(selected->ready_epoch, 1u);
    EXPECT_EQ(selected->source_plan, (std::vector<std::string>{primary.source_key(), backup.source_key()}));
    EXPECT_EQ(selected->source_priorities, (std::vector<std::uint32_t>{10, 20}));
    EXPECT_EQ(selected->selection_policy, "FALLBACK_ON_SOURCE_FAILURE");
    EXPECT_TRUE(selected->rejected_sources.empty()); EXPECT_EQ(selected->selection_policy_version, 1u);
}
TEST_F(MultiFeed, FallbackRequiresExplicitFailureAndPrimaryOnlyNeverFallsBack) {
    for (const auto policy : {SimulatorSourcePolicy::PRIMARY_ONLY, SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE}) {
        book = std::make_shared<SimulatorQuoteBook>();
        plan(policy); quotes();
        now = 1; provider->status(md::MarketDataStreamStatus::DISCONNECTED);
        const auto selected = book->select("EURUSD", now).quote;
        if (policy == SimulatorSourcePolicy::PRIMARY_ONLY) EXPECT_FALSE(selected);
        else {
            ASSERT_TRUE(selected); EXPECT_EQ(selected->provider_key, 2u);
            EXPECT_EQ(selected->rejected_sources, (std::vector<std::string>{primary.source_key() + ":SOURCE_FAILURE"}));
        }
        secondary.reset(); binding.reset(); now = 0;
    }
}
TEST_F(MultiFeed, MissingOrStalePrimaryIsNotAFailureFallbackTrigger) {
    plan(); ready(); alternate->status(md::MarketDataStreamStatus::READY); alternate->emit(0, 200);
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    provider->emit(0, 100); now = 101; alternate->emit(101, 201);
    EXPECT_EQ(book->select("EURUSD", now).availability, SimulatorQuoteAvailability::STALE);
    EXPECT_FALSE(book->select("EURUSD", now).quote);
}
TEST_F(MultiFeed, StickyBackupClosesOnBackupAfterPrimaryRecovers) {
    plan(); quotes(); provider->status(md::MarketDataStreamStatus::DISCONNECTED);
    auto simulator = waiting(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    ASSERT_TRUE(simulator.process()); EXPECT_EQ(simulator.query(id)->open_quote->provider_key, 2u);
    now = 60000; ready(); provider->emit(60000, 1); alternate->emit(60000, 201);
    ASSERT_TRUE(simulator.advance_to(now));
    EXPECT_EQ(simulator.query(id)->outcome, TradeState::WIN);
    EXPECT_EQ(simulator.query(id)->close_quote->provider_key, 2u);
}
TEST_F(MultiFeed, SecondaryNeverClosesAPrimaryTradeAfterDisconnect) {
    plan(); quotes(); auto simulator = waiting();
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 60000; provider->status(md::MarketDataStreamStatus::DISCONNECTED); alternate->emit(60000, 201);
    ASSERT_TRUE(simulator.advance_to(now)); EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.account().exposure_minor, 1000); EXPECT_FALSE(simulator.query(id)->net_profit_minor);
}
TEST_F(MultiFeed, ReconnectRetainsGenerationButChangesEpochAndStrictSettlementFails) {
    plan(); quotes(); const auto generation = binding->generation();
    auto simulator = waiting(); const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 1; provider->status(md::MarketDataStreamStatus::DISCONNECTED);
    now = 2; ready(); EXPECT_EQ(binding->generation(), generation); EXPECT_EQ(book->ready_epoch(generation), 2u);
    EXPECT_FALSE(book->select("EURUSD", 2).quote);
    provider->emit(2, 100); ready(); EXPECT_EQ(book->ready_epoch(generation), 2u); // Duplicate READY is not reconnect.
    now = 60000; provider->emit(60000, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.query(id)->open_quote->ready_epoch, 1u);
}
TEST_F(MultiFeed, OldEpochAndWrongIdentityObservationsAreRejected) {
    plan(); quotes(); const auto old = *book->select("EURUSD", 0).quote;
    now = 1; provider->status(md::MarketDataStreamStatus::DISCONNECTED); ready();
    EXPECT_FALSE(book->observe(binding->generation(), old.ready_epoch, old));
    auto wrong = old; wrong.ready_epoch = 2; wrong.received_ms = 1; wrong.source_key = "wrong";
    EXPECT_FALSE(book->observe(binding->generation(), 2, wrong));
    EXPECT_FALSE(book->select("EURUSD", 1).quote);
    provider->emit(1, 101); EXPECT_EQ(book->select("EURUSD", 1).quote->ready_epoch, 2u);
}
TEST_F(MultiFeed, LatePreExpiryEvidenceSettlesOnlyAtBoundedDeadline) {
    plan(); quotes(); auto simulator = waiting(100);
    int callbacks = 0;
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}, [&](const auto&) { ++callbacks; });
    simulator.process(); now = 60000; simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::OPEN); EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(simulator.account().exposure_minor, 1000);
    now = 60050; provider->emit(59999, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::OPEN);
    now = 60100; simulator.advance_to(now);
    const auto result = *simulator.query(id); EXPECT_EQ(result.outcome, TradeState::WIN);
    EXPECT_EQ(result.expiry_ms, 60000); EXPECT_EQ(result.wait_deadline_ms, 60100);
    EXPECT_EQ(result.finalization_ms, 60100); EXPECT_EQ(result.close_quote->timestamp_ms, 59999);
    EXPECT_EQ(result.close_quote->received_ms, 60050); EXPECT_EQ(callbacks, 1);
    now = 60101; provider->emit(59999, 1); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->outcome, TradeState::WIN); EXPECT_EQ(callbacks, 1);
}
TEST_F(MultiFeed, PostExpiryPriceCannotReplaceLateExpiryEvidence) {
    plan(); quotes(); auto simulator = waiting(100);
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 60050; provider->emit(59999, 101); provider->emit(60050, 1);
    now = 60100; simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->outcome, TradeState::WIN);
    EXPECT_EQ(simulator.query(id)->close_quote->timestamp_ms, 59999);
}
TEST_F(MultiFeed, MissingExpiryEvidenceAtDeadlineStaysUnresolvedWithoutRepaint) {
    plan(); quotes(); auto simulator = waiting(100); int callbacks = 0;
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}, [&](const auto&) { ++callbacks; });
    simulator.process(); now = 60050; provider->emit(60050, 101);
    now = 60100; simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.query(id)->finalization_ms, now); EXPECT_EQ(callbacks, 1);
    now = 60101; provider->emit(60000, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.account().exposure_minor, 1000); EXPECT_EQ(callbacks, 1);
}
TEST_F(MultiFeed, CoarseAdvanceDoesNotAdmitArrivalsBeyondDeadline) {
    plan(); quotes(); auto simulator = waiting(100);
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 60200; provider->emit(60000, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.query(id)->finalization_ms, 60100);
}
TEST_F(MultiFeed, InclusiveDeadlineAcceptsExpiryTickButZeroWaitDoesNotAcceptLateArrival) {
    plan(); quotes(); auto simulator = waiting(100);
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 60100; provider->emit(60000, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->outcome, TradeState::WIN);
    auto zero = waiting(); const auto other = *zero.enqueue({"EURUSD", OrderType::BUY, 1000, 60});
    // Future owner receives cannot move this independent zero-wait scenario's opening to time zero.
    zero.process(); EXPECT_EQ(zero.query(other)->open_quote->price_units, 10000);
    zero.advance_to(60000); EXPECT_EQ(zero.query(other)->phase, SimulatorTradePhase::UNRESOLVED);
}
TEST_F(MultiFeed, FutureSourceIsRejectedAndShutdownDuringWaitKeepsExposure) {
    plan(); quotes(); auto simulator = waiting(100);
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    now = 60000; provider->emit(60001, 101); simulator.advance_to(now);
    EXPECT_FALSE(book->select("EURUSD", 60000).quote);
    simulator.shutdown(); EXPECT_EQ(simulator.query(id)->phase, SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(simulator.account().exposure_minor, 1000); EXPECT_EQ(simulator.query(id)->finalization_ms, 60000);
}
TEST_F(MultiFeed, ResponseDelayStartsAtFinalizationAndNotEconomicExpiry) {
    plan(); quotes();
    SimulatorCore simulator({"paper", CurrencyType::USD, 2, 100000}, {0, 75, 100, 16, 100},
        policy(), book->asof_selector());
    int callbacks = 0;
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}, [&](const auto&) { ++callbacks; });
    simulator.process(); now = 60100; provider->emit(60000, 101); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(id)->finalization_ms, now); EXPECT_EQ(callbacks, 0);
    now = 60174; simulator.advance_to(now); EXPECT_EQ(callbacks, 0);
    now = 60175; simulator.advance_to(now); EXPECT_EQ(callbacks, 1);
    EXPECT_EQ(simulator.query(id)->callback_ms, now); simulator.process(); EXPECT_EQ(callbacks, 1);
}
TEST_F(MultiFeed, TeardownPermitsOpeningFallbackButCannotCloseOldGeneration) {
    plan(); quotes(); auto simulator = waiting();
    const auto first = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    const auto old_generation = binding->generation(); const auto callback = provider->on_tick_data();
    const auto old_handle = provider->handle;
    binding.reset(); EXPECT_EQ(book->select("EURUSD", 0).quote->provider_key, 2u);
    binding = make_binding(provider, primary); EXPECT_GT(binding->generation(), old_generation);
    ready();
    auto stale = std::make_unique<md::TickDataBatch>(); stale->subscription = old_handle;
    stale->symbol = old_handle.symbol; stale->type = md::MarketDataType::TICKS; stale->price_digits = 2;
    Tick tick; tick.reference = 999; stale->items.push_back(tick);
    callback(std::move(stale));
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    EXPECT_FALSE(book->status(old_generation, true, 0));
    now = 60000; ready(); provider->emit(60000, 101); alternate->emit(60000, 201); simulator.advance_to(now);
    EXPECT_EQ(simulator.query(first)->phase, SimulatorTradePhase::UNRESOLVED);
}
TEST(SimulatorMultiSourceTest, InvalidPlanAndSourceRebindingAreRejected) {
    const SimulatorSourcePlanEntry a{1, "raw", SimulatorPriceSide::REFERENCE, 2, 1};
    for (int scenario = 0; scenario < 5; ++scenario) {
        auto book = std::make_shared<SimulatorQuoteBook>(); auto b = a; b.provider_key = 2; b.priority = 2;
        if (scenario == 0) b.priority = a.priority;
        if (scenario == 1) b.side = SimulatorPriceSide::BID;
        if (scenario == 2) b.price_decimals = 3;
        if (scenario == 3) b.compatibility_profile = "convert-v1";
        if (scenario == 4) b = a;
        EXPECT_FALSE(book->configure_sources("X", {a, b}));
    }
    auto book = std::make_shared<SimulatorQuoteBook>(); ASSERT_TRUE(book->configure_sources("X", {a}));
    EXPECT_FALSE(book->configure_sources("X", {a})); EXPECT_EQ(book->bind("X", 100), 0u);
    auto other = a; other.provider_symbol = "other"; EXPECT_EQ(book->bind("X", 100, other), 0u);
    EXPECT_NE(book->bind("X", 100, a), 0u); EXPECT_EQ(book->bind("X", 100, a), 0u);
}
TEST(SimulatorMultiSourceTest, WaitOverflowFailsBeforeReservationAndNegativeWaitIsInvalid) {
    EXPECT_THROW(SimulatorCore((SimulatorAccountConfig{"a", CurrencyType::USD, 2, 10000}),
        (SimulatorExecutionConfig{0, 0, 0, 16, -1}), policy(), SimulatorQuoteFixture({})), std::invalid_argument);
    SimulatorCore simulator({"a", CurrencyType::USD, 2, 10000},
        {0, 0, 100, 16, (std::numeric_limits<std::int64_t>::max)()}, policy(), SimulatorQuoteFixture({}));
    const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}); simulator.process();
    EXPECT_EQ(simulator.query(id)->error, TradeErrorCode::INVALID_EXPIRY_TIME);
    EXPECT_EQ(simulator.account().reserved_minor, 0); EXPECT_EQ(simulator.account().exposure_minor, 0);
}
TEST(SimulatorMultiSourceTest, ExplicitObservationReplayIsIdempotentAndConflictsFailClosed) {
    auto book = std::make_shared<SimulatorQuoteBook>(); const auto generation = book->bind("EURUSD", 100);
    book->accept(generation, true); book->status(generation, true, 0);
    SimulatorTick tick{"EURUSD", 0, 10000, 1000};
    ASSERT_TRUE(book->observe(generation, 1, tick));
    book->status(generation, true, 1); // A duplicate READY cannot start a new epoch.
    EXPECT_TRUE(book->observe(generation, 1, tick));
    EXPECT_EQ(book->select("EURUSD", 1).quote->observation_id, 1000u);
    tick.price_units = 10001; EXPECT_FALSE(book->observe(generation, 1, tick));
    EXPECT_EQ(book->select("EURUSD", 1).availability, SimulatorQuoteAvailability::BLOCKED);
}
TEST(SimulatorMultiSourceTest, LocallyAllocatedObservationCannotReuseAnExplicitReplayId) {
    auto book = std::make_shared<SimulatorQuoteBook>(); const auto generation = book->bind("EURUSD", 100);
    book->accept(generation, true); book->status(generation, true, 0);
    SimulatorTick tick{"EURUSD", 0, 10000, 3}; ASSERT_TRUE(book->observe(generation, tick));
    tick.price_units = 10001; tick.observation_id = 0; ASSERT_TRUE(book->observe(generation, tick));
    EXPECT_EQ(book->select("EURUSD", 0).quote->observation_id, 4u);
}
TEST(SimulatorMultiSourceTest, RepeatedPriceStillRetainsAnExplicitReplayIdentityForConflictDetection) {
    auto book = std::make_shared<SimulatorQuoteBook>(); const auto generation = book->bind("EURUSD", 100);
    book->accept(generation, true); book->status(generation, true, 0);
    SimulatorTick tick{"EURUSD", 0, 10000, 1000}; ASSERT_TRUE(book->observe(generation, tick));
    tick.observation_id = 1001; ASSERT_TRUE(book->observe(generation, tick));
    EXPECT_EQ(book->select("EURUSD", 0).quote->observation_id, 1001u);
    tick.price_units = 10001; EXPECT_FALSE(book->observe(generation, tick));
    EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::BLOCKED);
}
TEST(SimulatorMultiSourceTest, ExplicitReplayConflictsIncludeProvenanceNotOnlyFinancialBytes) {
    for (int scenario = 0; scenario < 7; ++scenario) {
        auto book = std::make_shared<SimulatorQuoteBook>(); const auto generation = book->bind("EURUSD", 100);
        book->accept(generation, true); book->status(generation, true, 0);
        SimulatorTick tick{"EURUSD", 0, 10000, 1000}; ASSERT_TRUE(book->observe(generation, tick));
        if (scenario == 0) tick.source_key = "changed";
        if (scenario == 1) tick.subscription_identity = "changed";
        if (scenario == 2) tick.selection_policy_version = 2;
        if (scenario == 3) tick.selection_policy = "changed";
        if (scenario == 4) tick.source_plan = {"changed"};
        if (scenario == 5) tick.source_priorities = {999};
        if (scenario == 6) tick.rejected_sources = {"changed"};
        EXPECT_FALSE(book->observe(generation, tick));
        EXPECT_EQ(book->select("EURUSD", 0).availability, SimulatorQuoteAvailability::BLOCKED);
    }
}
TEST_F(MarketFeed, CrossedMidAndOverflowingQuotesNeverBecomeEvidence) {
    bind(SimulatorPriceSide::MID); ready();
    auto batch = std::make_unique<md::TickDataBatch>(); batch->subscription = provider->handle;
    batch->symbol = provider->handle.symbol; batch->price_digits = 2;
    Tick tick; tick.bid = 101; tick.ask = 100; batch->items.push_back(tick);
    tick.bid = (std::numeric_limits<double>::max)(); tick.ask = tick.bid; batch->items.push_back(tick);
    provider->on_tick_data()(std::move(batch));
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
}
TEST_F(MarketFeed, ReentrantClockCannotRelabelAnOldBatchWithANewReadyEpoch) {
    bool reconnect = false;
    binding = std::make_unique<SimulatorMarketDataBinding>(router, provider, book,
        SimulatorMarketDataConfig{md::MarketDataProviderId{1}, "EURUSD.raw", "EURUSD",
            SimulatorPriceSide::REFERENCE, 2, 100}, [&] {
                if (reconnect) {
                    reconnect = false;
                    provider->status(md::MarketDataStreamStatus::DISCONNECTED);
                    ready();
                }
                return now;
            });
    ready(); reconnect = true; provider->emit(0, 100);
    EXPECT_EQ(book->ready_epoch(binding->generation()), 2u);
    EXPECT_FALSE(book->select("EURUSD", 0).quote);
    provider->emit(0, 101); EXPECT_EQ(book->select("EURUSD", 0).quote->ready_epoch, 2u);
}
TEST(SimulatorMultiSourceTest, EmptyLegacySelectorRetainsConstructorValidation) {
    EXPECT_THROW(SimulatorCore((SimulatorAccountConfig{"a", CurrencyType::USD, 2, 10000}), {},
        policy(), SimulatorCore::quote_selector_t{}), std::invalid_argument);
}
TEST(SimulatorMultiSourceTest, SameScriptReplaysExactProvenanceOutcomeAndCallbackBytes) {
    auto run = [] {
        auto book = std::make_shared<SimulatorQuoteBook>();
        SimulatorSourcePlanEntry p{1, "raw", SimulatorPriceSide::REFERENCE, 2, 1};
        SimulatorSourcePlanEntry b{2, "alt", SimulatorPriceSide::REFERENCE, 2, 2};
        if (!book->configure_sources("EURUSD", {b, p}, SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE))
            throw std::runtime_error("replay plan");
        const auto first = book->bind("EURUSD", 100, p, 11);
        const auto second = book->bind("EURUSD", 100, b, 22);
        for (const auto gen : {first, second}) { book->accept(gen, true); book->status(gen, true, 0); }
        auto emit = [&](std::uint64_t gen, const SimulatorSourcePlanEntry& entry,
                        std::int64_t source, std::int64_t receive, std::int64_t value, std::size_t id) {
            SimulatorTick tick{"EURUSD", source, value, id}; tick.received_ms = receive;
            tick.provider_key = entry.provider_key; tick.provider_symbol = entry.provider_symbol;
            tick.provider_instance = entry.provider_key * 11; tick.price_decimals = entry.price_decimals;
            tick.compatibility_profile = entry.compatibility_profile;
            if (!book->observe(gen, 1, std::move(tick))) throw std::runtime_error("replay quote");
        };
        emit(first, p, 0, 0, 10000, 10); emit(second, b, 0, 0, 20000, 20);
        book->status(first, false, 1);
        SimulatorCore simulator({"a", CurrencyType::USD, 2, 100000}, {0, 0, 100, 16, 100},
            policy(), book->asof_selector(), 1);
        auto evidence = [](const SimulatorTick& q) {
            return nlohmann::json{{"source", q.source_key}, {"identity", q.subscription_identity},
                {"generation", q.source_generation}, {"epoch", q.ready_epoch}, {"instance", q.provider_instance},
                {"symbol", q.provider_symbol}, {"side", static_cast<int>(q.price_side)}, {"scale", q.price_decimals},
                {"id", q.observation_id}, {"source_ms", q.timestamp_ms}, {"receive_ms", q.received_ms},
                {"price", q.price_units}, {"profile", q.compatibility_profile}, {"plan", q.source_plan},
                {"priorities", q.source_priorities}, {"rejected", q.rejected_sources},
                {"policy", q.selection_policy}, {"policy_version", q.selection_policy_version}};
        };
        std::string bytes;
        const auto id = *simulator.enqueue({"EURUSD", OrderType::BUY, 1000, 60}, [&](const SimulatorTrade& t) {
            bytes = nlohmann::json{{"open", evidence(*t.open_quote)}, {"close", evidence(*t.close_quote)},
                {"expiry", *t.expiry_ms}, {"deadline", *t.wait_deadline_ms}, {"final", *t.finalization_ms},
                {"callback", *t.callback_ms}, {"outcome", static_cast<int>(t.outcome)},
                {"profit", *t.net_profit_minor}}.dump();
        });
        simulator.process(); emit(second, b, 60001, 60051, 20100, 21);
        simulator.advance_to(60101);
        EXPECT_EQ(simulator.query(id)->outcome, TradeState::WIN);
        EXPECT_EQ(simulator.account().balance_minor, 100750);
        return bytes;
    };
    const auto first = run(); EXPECT_FALSE(first.empty()); EXPECT_EQ(first, run());
}
} // namespace
int main(int argc, char** argv) { testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
