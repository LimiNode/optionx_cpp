#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_MARKET_DATA_BINDING_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_MARKET_DATA_BINDING_HPP_INCLUDED

/// \file SimulatorMarketDataBinding.hpp
/// \brief Owner-scoped Router binding and readiness handling.

#include <cmath>

namespace optionx::platforms::simulator {

/// \class SimulatorMarketDataBinding
/// \brief Single-owner scoped binding, not a new provider or subscription framework.
/// Host owns Router and keeps providers alive through pending subscribe/unsubscribe
/// and Router shutdown. Callbacks must dispatch to this same owner thread.
/// The owner clock must remain valid through shutdown, including binding destruction.
class SimulatorMarketDataBinding {
public:
    using clock_t = std::function<std::int64_t()>;

    /// \brief Owned ingress for a manual checkpoint. Resolve READY epochs in observation order.
    struct Observation {
        std::uint64_t generation = 0;
        bool ready = false;
        std::optional<SimulatorTick> tick;

        void apply(SimulatorQuoteBook& book, std::int64_t received_ms) {
            if (!generation) book.block();
            else if (!tick) book.status(generation, ready, received_ms);
            else {
                tick->received_ms = received_ms;
                book.observe(generation, book.ready_epoch(generation), std::move(*tick));
            }
        }
    };
    using ingress_t = std::function<void(Observation)>;

    SimulatorMarketDataBinding(market_data::MarketDataRouter& router,
        std::shared_ptr<market_data::BaseMarketDataProvider> provider,
        std::shared_ptr<SimulatorQuoteBook> book, SimulatorMarketDataConfig config, clock_t clock,
        ingress_t ingress = {})
        : m_provider(std::move(provider)), m_book(std::move(book)) {
        if (!m_provider || !m_book || !clock || !config.provider_key ||
            config.provider_symbol.empty() || config.provider_symbol.size() > 64 ||
            config.price_decimals > 8 || config.max_quote_age_ms < 0 ||
            simulator_price_code(config.price_side) < 0 ||
            router.registered_provider_id(m_provider->provider_id()) != config.provider_key)
            throw std::invalid_argument("simulator market-data binding");
        const auto bound_at = clock();
        if (bound_at < 0) throw std::invalid_argument("simulator binding clock");
        if (config.source_priority) {
            m_generation = m_book->bind(config.simulator_symbol, config.max_quote_age_ms,
                {config.provider_key.value(), config.provider_symbol, config.price_side,
                 config.price_decimals, *config.source_priority, config.compatibility_profile}, m_provider->provider_id(), bound_at);
        } else m_generation = m_book->bind(config.simulator_symbol, config.max_quote_age_ms, bound_at);
        if (!m_generation) throw std::invalid_argument("simulator source already bound or capacity exhausted");
        try {
            m_subscriber = std::make_shared<Subscriber>(m_book, config, std::move(clock),
                m_provider->provider_id(), m_generation);
            m_subscriber->ingress = std::move(ingress);
            const std::weak_ptr<Subscriber> weak = m_subscriber;
            m_route = router.subscribe_ticks(config.provider_key, m_subscriber,
                market_data::TickSubscriptionRequest(config.provider_symbol), [weak](auto result) {
                    if (const auto subscriber = weak.lock()) subscriber->accepted(result);
                });
            if (!m_route.valid()) throw std::runtime_error("simulator route rejected");
        } catch (...) {
            if (m_subscriber) m_subscriber->enabled.store(false);
            m_book->unbind(m_generation);
            throw;
        }
    }
    SimulatorMarketDataBinding(const SimulatorMarketDataBinding&) = delete;
    SimulatorMarketDataBinding& operator=(const SimulatorMarketDataBinding&) = delete;
    ~SimulatorMarketDataBinding() { shutdown(); }
    void shutdown() noexcept {
        auto subscriber = std::move(m_subscriber);
        if (!subscriber) return;
        subscriber->enabled.store(false);
        auto route = std::move(m_route);
        const auto book = m_book;
        [[maybe_unused]] const auto provider = m_provider;
        const auto generation = m_generation;
        book->fence_generation(generation); // Fence ingress before invoking host code.
        if (subscriber->owner == std::this_thread::get_id()) {
            try { book->unbind(generation, subscriber->clock()); }
            catch (...) { book->block(); }
        } else book->block();
        route.reset();
    }
    std::uint64_t generation() const noexcept { return m_generation; }
    market_data::MarketDataSubscriptionHandle subscription() const { return m_route.provider_subscription(); }
private:
    struct Subscriber : market_data::IMarketDataSubscriber {
        std::weak_ptr<SimulatorQuoteBook> book;
        SimulatorMarketDataConfig config;
        clock_t clock;
        ingress_t ingress;
        std::atomic_bool enabled{true};
        const std::thread::id owner = std::this_thread::get_id();
        std::uint64_t instance;
        std::uint64_t generation;
        market_data::MarketDataSubscriptionHandle handle;
        Subscriber(std::shared_ptr<SimulatorQuoteBook> value, SimulatorMarketDataConfig settings,
                   clock_t time, std::uint64_t provider, std::uint64_t epoch)
            : book(value), config(std::move(settings)), clock(std::move(time)), instance(provider), generation(epoch) {}
        bool on_owner(const std::shared_ptr<SimulatorQuoteBook>& value) const {
            if (!enabled.load()) return false;
            if (owner == std::this_thread::get_id()) return true;
            value->block(); return false;
        }
        bool matches(const market_data::MarketDataSubscriptionHandle& incoming) const {
            return handle.valid() && incoming.provider_id == instance && incoming.id == handle.id &&
                incoming.symbol == config.provider_symbol && incoming.stream_type == market_data::MarketDataType::TICKS;
        }
        void accepted(const market_data::MarketDataSubscriptionResult& result) {
            if (auto value = book.lock()) {
                if (!on_owner(value)) return;
                if (result.status != market_data::MarketDataSubscriptionStatus::SUBSCRIBED ||
                    result.subscription.provider_id != instance || result.subscription.symbol != config.provider_symbol) {
                    value->accept(generation, false); return;
                }
                handle = result.subscription;
                value->accept(generation, true);
            }
        }
        void on_market_data_status(const market_data::MarketDataStatusUpdate& update) override {
            if (auto value = book.lock()) {
                if (!on_owner(value) || !matches(update.subscription)) return;
                try {
                    const bool ready = update.status == market_data::MarketDataStreamStatus::READY;
                    if (ingress) ingress({generation, ready, {}});
                    else value->status(generation, ready, clock());
                }
                catch (...) { value->block(); }
            }
        }
        static std::optional<std::int64_t> units(const Tick& tick, MarketPriceType side, std::uint32_t decimals) {
            std::int64_t scale = 1;
            for (std::uint32_t i = 0; i < decimals; ++i) scale *= 10;
            double price = 0;
            switch (side) {
            case MarketPriceType::BID: price = tick.bid; break;
            case MarketPriceType::ASK: price = tick.ask; break;
            case MarketPriceType::REFERENCE: price = tick.reference; break;
            case MarketPriceType::MID: {
                if (!std::isfinite(tick.bid) || !std::isfinite(tick.ask) || tick.bid <= 0 || tick.ask < tick.bid) return {};
                // Quotes on the declared decimal grid can have the same midpoint
                // but different floating-point sums. Round a positive half-tick up.
                const auto factor = static_cast<double>(scale);
                if (tick.ask < std::ldexp(1.0, 52) / factor) {
                    // Scaling a grid price can land exactly half a unit above
                    // its integer near the precision limit. Check both neighbors.
                    const auto grid_units = [factor](double value) -> std::optional<std::int64_t> {
                        const auto lower = std::floor(value * factor);
                        if (lower / factor == value) return static_cast<std::int64_t>(lower);
                        if ((lower + 1) / factor == value) return static_cast<std::int64_t>(lower + 1);
                        return {};
                    };
                    const auto bid = grid_units(tick.bid);
                    const auto ask = grid_units(tick.ask);
                    if (bid && ask) {
                        return *ask - (*ask - *bid) / 2;
                    }
                }
                // Do not round individual legs of an off-grid quote.
                price = tick.bid / 2 + tick.ask / 2;
                break;
            }
            default: return {};
            }
            if (!std::isfinite(price) || price <= 0) return {};
            const auto rounded = std::round(price * static_cast<double>(scale));
            if (!std::isfinite(rounded) || rounded < 1 || rounded >= std::ldexp(1.0, 63)) return {};
            return utils::to_fixed_point(price, scale);
        }
        void on_tick_data(const market_data::TickDataBatch& batch) override {
            if (auto value = book.lock()) {
                if (!on_owner(value) || !matches(batch.subscription)) return;
                try {
                    if (batch.items.size() > 4096 || batch.price_digits != config.price_decimals) {
                        if (ingress) ingress({});
                        else value->block();
                        return;
                    }
                    const auto epoch = ingress ? 0 : value->ready_epoch(generation);
                    const auto received = ingress ? 0 : clock();
                    for (const auto& tick : batch.items) {
                        if (tick.time_ms > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()) ||
                            tick.has_flag(MarketDataFlags::HISTORICAL) || tick.has_flag(MarketDataFlags::BACKFILL)) continue;
                        const auto price = units(tick, config.price_side, config.price_decimals);
                        if (!price) continue;
                        SimulatorTick quote{config.simulator_symbol, static_cast<std::int64_t>(tick.time_ms), *price};
                        quote.received_ms = received;
                        quote.provider_key = config.provider_key.value();
                        quote.provider_instance = instance;
                        quote.provider_received_ms = tick.received_ms;
                        quote.price_decimals = config.price_decimals;
                        quote.price_side = config.price_side;
                        quote.provider_symbol = config.provider_symbol;
                        quote.compatibility_profile = config.compatibility_profile;
                        if (ingress) ingress({generation, false, std::move(quote)});
                        else value->observe(generation, epoch, std::move(quote));
                    }
                } catch (...) { value->block(); }
            }
        }
    };
    std::shared_ptr<market_data::BaseMarketDataProvider> m_provider;
    std::shared_ptr<SimulatorQuoteBook> m_book;
    std::uint64_t m_generation = 0;
    std::shared_ptr<Subscriber> m_subscriber;
    market_data::MarketDataRouterSubscription m_route;
};

} // namespace optionx::platforms::simulator

namespace optionx::platforms {

    using simulator::SimulatorMarketDataBinding;

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_MARKET_DATA_BINDING_HPP_INCLUDED
