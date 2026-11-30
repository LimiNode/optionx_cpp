#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_BOOK_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_BOOK_HPP_INCLUDED
/// \file SimulatorQuoteBook.hpp
/// \brief Bounded owner-thread quote evidence; source and receive time are distinct.
#include <atomic>
#include <map>
#include <thread>

namespace optionx::platforms {

enum class SimulatorQuoteAvailability { VALID, MISSING, NOT_READY, STALE, BLOCKED };
struct SimulatorQuoteDecision {
    SimulatorQuoteAvailability availability = SimulatorQuoteAvailability::MISSING;
    std::optional<SimulatorTick> quote;
};

enum class SimulatorSourcePolicy { PRIMARY_ONLY, FALLBACK_ON_SOURCE_FAILURE };
/// \brief Immutable host-declared source; only identity side/scale compatibility is supported.
struct SimulatorSourcePlanEntry {
    std::uint64_t provider_key = 0;
    std::string provider_symbol;
    SimulatorPriceSide side = SimulatorPriceSide::REFERENCE;
    std::uint32_t price_decimals = 5;
    std::uint32_t priority = 0;
    std::string compatibility_profile = "identity-v1";

    std::string source_key() const {
        std::string result;
        for (const auto& field : {std::to_string(provider_key), provider_symbol,
             std::to_string(static_cast<int>(side)), std::to_string(price_decimals), compatibility_profile})
            result += std::to_string(field.size()) + ":" + field;
        return result;
    }
};

/// \class SimulatorQuoteBook
/// \brief Bounded evidence over existing Router bindings; explicit priority, strict sticky settlement.
class SimulatorQuoteBook : public std::enable_shared_from_this<SimulatorQuoteBook> {
public:
    explicit SimulatorQuoteBook(std::size_t max_events = 4096, std::size_t max_bindings = 64)
        : m_owner(std::this_thread::get_id()), m_max_events(max_events), m_max_bindings(max_bindings) {
        if (!max_events || max_events > 1000000 || !max_bindings || max_bindings > 256)
            throw std::invalid_argument("simulator quote book bounds");
        m_sources.reserve(max_bindings);
    }
    SimulatorQuoteBook(const SimulatorQuoteBook&) = delete;
    SimulatorQuoteBook& operator=(const SimulatorQuoteBook&) = delete;

    /// \brief Configure once, before binding; no silent source plan edits or numeric conversions.
    bool configure_sources(const std::string& symbol, std::vector<SimulatorSourcePlanEntry> entries,
                           SimulatorSourcePolicy policy = SimulatorSourcePolicy::PRIMARY_ONLY) {
        if (!owner() || m_blocked || symbol.empty() || symbol.size() > 64 || entries.empty() ||
            entries.size() > m_max_bindings || m_plans.count(symbol) || m_current.count(symbol) ||
            m_plans.size() == m_max_bindings ||
            (policy != SimulatorSourcePolicy::PRIMARY_ONLY && policy != SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE)) return false;
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.priority < b.priority; });
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (!e.provider_key || e.provider_symbol.empty() || e.provider_symbol.size() > 64 ||
                e.side < SimulatorPriceSide::BID || e.side > SimulatorPriceSide::REFERENCE ||
                e.price_decimals > 8 || e.compatibility_profile != "identity-v1" ||
                e.side != entries.front().side || e.price_decimals != entries.front().price_decimals ||
                (i && entries[i - 1].priority == e.priority)) return false;
            for (std::size_t j = 0; j < i; ++j) if (entries[j].source_key() == e.source_key()) return false;
        }
        m_plans.emplace(symbol, Plan{std::move(entries), policy});
        return true;
    }

    /// \brief Allocates a never-reused generation; replacement requires explicit unbind.
    std::uint64_t bind(std::string symbol, std::int64_t max_age_ms) {
        if (!owner()) return 0;
        return bind(std::move(symbol), max_age_ms, m_last_received);
    }
    /// \brief Records owner-time availability for historical generation selection.
    std::uint64_t bind(std::string symbol, std::int64_t max_age_ms, std::int64_t bound_at_ms) {
        if (!owner() || m_blocked || symbol.empty() || symbol.size() > 64 || max_age_ms < 0 ||
            bound_at_ms < 0 || m_sources.size() == m_max_bindings || m_plans.count(symbol)) return 0;
        auto existing = m_current.find(symbol);
        if (existing != m_current.end() && m_sources[existing->second].active) return 0;
        if (!stamp(bound_at_ms)) return 0;
        const auto index = m_sources.size();
        try {
            Source source{symbol, max_age_ms, true, false, {}};
            source.bound_at_ms = bound_at_ms;
            m_sources.push_back(std::move(source));
            m_current[std::move(symbol)] = index;
        } catch (...) { block(); throw; }
        return index + 1;
    }
    /// \brief A planned source may rebind only after teardown, allocating a new generation.
    std::uint64_t bind(const std::string& symbol, std::int64_t max_age_ms, const SimulatorSourcePlanEntry& entry,
                       std::uint64_t provider_instance = 0) {
        if (!owner()) return 0;
        return bind(symbol, max_age_ms, entry, provider_instance, m_last_received);
    }
    /// \brief Planned-source equivalent of timed bind, on the same owner clock.
    std::uint64_t bind(const std::string& symbol, std::int64_t max_age_ms, const SimulatorSourcePlanEntry& entry,
                       std::uint64_t provider_instance, std::int64_t bound_at_ms) {
        if (!owner() || m_blocked || max_age_ms < 0 || bound_at_ms < 0 || m_sources.size() == m_max_bindings) return 0;
        const auto plan = m_plans.find(symbol);
        if (plan == m_plans.end()) return 0;
        const auto key = entry.source_key();
        bool listed = false;
        for (const auto& e : plan->second.entries) if (e.source_key() == key && e.priority == entry.priority) listed = true;
        if (!listed) return 0;
        for (const auto& source : m_sources) if (source.active && source.symbol == symbol && source.key == key) return 0;
        if (!stamp(bound_at_ms)) return 0;
        Source source{symbol, max_age_ms, true, false, {}};
        source.bound_at_ms = bound_at_ms;
        source.key = key;
        source.identity = std::to_string(symbol.size()) + ":" + symbol + key;
        source.spec = entry;
        if (provider_instance) source.instance = provider_instance;
        m_sources.push_back(std::move(source));
        return m_sources.size();
    }
    void unbind(std::uint64_t generation) noexcept {
        if (!owner()) return;
        unbind_impl(generation, m_last_received);
    }
    /// \brief Revokes ingress now while retaining evidence strictly before teardown time.
    void unbind(std::uint64_t generation, std::int64_t unbound_at_ms) noexcept {
        unbind_impl(generation, unbound_at_ms);
    }
    void accept(std::uint64_t generation, bool accepted) noexcept {
        if (auto* source = current(generation)) source->accepted = accepted;
    }
    void block() noexcept { m_blocked.store(true); }

    bool status(std::uint64_t generation, bool ready, std::int64_t received) {
        auto* source = current(generation);
        if (!source || !stamp(received)) return false;
        if (source->has_status && source->ready == ready) return true;
        if (ready) ++source->epoch;
        source->ready = ready;
        source->has_status = true;
        return append(*source, {received, true, ready, {}});
    }
    std::uint64_t ready_epoch(std::uint64_t generation) const noexcept {
        if (!owner() || !generation || generation > m_sources.size()) return 0;
        const auto& source = m_sources[static_cast<std::size_t>(generation - 1)];
        return source.active && source.ready ? source.epoch : 0;
    }
    bool observe(std::uint64_t generation, SimulatorTick tick) {
        return observe(generation, ready_epoch(generation), std::move(tick));
    }
    /// \brief Replay/queued observations carry the epoch captured at ingress, never a fresh lookup.
    bool observe(std::uint64_t generation, std::uint64_t epoch, SimulatorTick tick) {
        auto* source = current(generation);
        if (!source || !source->accepted || !source->ready || !epoch || epoch != source->epoch ||
            (tick.source_generation && tick.source_generation != generation) ||
            (tick.ready_epoch && tick.ready_epoch != epoch) || tick.symbol != source->symbol ||
            tick.received_ms < 0 || tick.timestamp_ms < 0 ||
            tick.timestamp_ms > tick.received_ms || tick.price_units <= 0) return false;
        if (!source->key.empty()) {
            if (tick.provider_key != source->spec.provider_key || tick.provider_symbol != source->spec.provider_symbol ||
                tick.price_side != source->spec.side || tick.price_decimals != source->spec.price_decimals ||
                (!tick.source_key.empty() && tick.source_key != source->key) ||
                (!tick.subscription_identity.empty() && tick.subscription_identity != source->identity) ||
                tick.compatibility_profile != source->spec.compatibility_profile ||
                (source->instance && *source->instance != tick.provider_instance)) return false;
            tick.source_key = source->key;
            tick.subscription_identity = source->identity;
        }
        tick.source_generation = generation;
        tick.ready_epoch = epoch;
        const bool explicit_identity = tick.observation_id != 0;
        if (tick.observation_id) {
            for (const auto& event : source->events) if (!event.status && event.tick.observation_id == tick.observation_id) {
                const auto& old = event.tick;
                const bool same = old.timestamp_ms == tick.timestamp_ms && old.received_ms == tick.received_ms &&
                    old.price_units == tick.price_units && old.ready_epoch == tick.ready_epoch &&
                    old.provider_key == tick.provider_key && old.provider_instance == tick.provider_instance &&
                    old.provider_received_ms == tick.provider_received_ms && old.price_decimals == tick.price_decimals &&
                    old.price_side == tick.price_side && old.provider_symbol == tick.provider_symbol &&
                    old.compatibility_profile == tick.compatibility_profile && old.source_key == tick.source_key &&
                    old.subscription_identity == tick.subscription_identity &&
                    old.selection_policy_version == tick.selection_policy_version &&
                    old.selection_policy == tick.selection_policy && old.source_plan == tick.source_plan &&
                    old.source_priorities == tick.source_priorities && old.rejected_sources == tick.rejected_sources;
                if (!same) block();
                return same;
            }
        } else {
            tick.observation_id = m_events + 1;
            for (const auto& event : source->events) if (!event.status && event.tick.observation_id >= tick.observation_id) {
                if (event.tick.observation_id == (std::numeric_limits<std::size_t>::max)()) { block(); return false; }
                tick.observation_id = event.tick.observation_id + 1;
            }
        }
        if (!stamp(tick.received_ms)) return false;
        source->instance = tick.provider_instance;
        // Suppress only a repeat of the latest accepted value for this source
        // timestamp in the current READY epoch. A later A after A -> B is a
        // new observation and must remain selectable.
        for (auto it = source->events.rbegin(); !explicit_identity && it != source->events.rend(); ++it) {
            if (it->status) break;
            if (it->tick.timestamp_ms == tick.timestamp_ms) {
                if (it->tick.price_units == tick.price_units) return true;
                break;
            }
        }
        const auto received = tick.received_ms;
        return append(*source, {received, false, false, std::move(tick)});
    }
    SimulatorQuoteDecision select(const std::string& symbol, std::int64_t event_ms) const {
        return select({symbol, event_ms, event_ms, {}});
    }
    SimulatorQuoteDecision select(const SimulatorQuoteRequest& request) const {
        if (!owner() || m_blocked) return {SimulatorQuoteAvailability::BLOCKED, {}};
        if (request.price_time_ms < 0 || request.receive_cutoff_ms < request.price_time_ms) return {};
        const auto plan = m_plans.find(request.symbol);
        if (request.opening_quote) {
            const auto& opening = *request.opening_quote;
            if (!opening.source_generation || opening.source_generation > m_sources.size()) return {};
            const auto& source = m_sources[static_cast<std::size_t>(opening.source_generation - 1)];
            if (source.symbol != request.symbol) return {};
            auto result = select_source(source, request);
            if (result.quote && (result.quote->ready_epoch != opening.ready_epoch ||
                result.quote->source_key != opening.source_key || result.quote->subscription_identity != opening.subscription_identity))
                return {SimulatorQuoteAvailability::NOT_READY, {}};
            if (result.quote) {
                result.quote->selection_policy_version = opening.selection_policy_version;
                result.quote->selection_policy = opening.selection_policy;
                result.quote->source_plan = opening.source_plan;
                result.quote->source_priorities = opening.source_priorities;
            }
            return result;
        }
        if (plan != m_plans.end()) {
            std::vector<std::string> keys, rejected;
            for (const auto& e : plan->second.entries) keys.push_back(e.source_key());
            for (const auto& e : plan->second.entries) {
                SimulatorQuoteDecision result{SimulatorQuoteAvailability::NOT_READY, {}};
                bool failure = false;
                for (auto it = m_sources.rbegin(); it != m_sources.rend(); ++it) {
                    if (it->symbol != request.symbol || it->key != e.source_key()) continue;
                    if (!source_bound_at(*it, request.receive_cutoff_ms)) continue;
                    result = select_source(*it, request);
                    bool disconnected = false;
                    for (const auto& event : it->events) if (event.received <= request.receive_cutoff_ms && event.status)
                        disconnected = !event.ready;
                    failure = !source_eligible(*it, request.receive_cutoff_ms) || disconnected;
                    break;
                }
                if (result.quote) {
                    result.quote->selection_policy_version = 1;
                    result.quote->selection_policy = plan->second.policy == SimulatorSourcePolicy::PRIMARY_ONLY
                        ? "PRIMARY_ONLY" : "FALLBACK_ON_SOURCE_FAILURE";
                    result.quote->source_plan = keys;
                    result.quote->source_priorities.clear();
                    for (const auto& e2 : plan->second.entries) result.quote->source_priorities.push_back(e2.priority);
                    result.quote->rejected_sources = std::move(rejected);
                    return result;
                }
                if (plan->second.policy == SimulatorSourcePolicy::PRIMARY_ONLY || !failure) return result;
                rejected.push_back(e.source_key() + ":SOURCE_FAILURE");
            }
            return {SimulatorQuoteAvailability::NOT_READY, {}};
        }
        const auto found = m_current.find(request.symbol);
        if (found == m_current.end()) return {};
        for (auto it = m_sources.rbegin(); it != m_sources.rend(); ++it) {
            if (it->symbol == request.symbol && source_bound_at(*it, request.receive_cutoff_ms))
                return select_source(*it, request);
        }
        return {};
    }
    /// \brief Explicit two-clock selector is required for multi-source sticky closing and waiting.
    SimulatorCore::asof_selector_t asof_selector() {
        const std::weak_ptr<SimulatorQuoteBook> weak = shared_from_this();
        return [weak](const SimulatorQuoteRequest& request) -> std::optional<SimulatorTick> {
            const auto book = weak.lock();
            return book ? book->select(request).quote : std::nullopt;
        };
    }
    /// \brief Selector captures weak lifetime only, never a raw binding or provider.
    SimulatorCore::quote_selector_t selector() {
        const std::weak_ptr<SimulatorQuoteBook> weak = shared_from_this();
        return [weak](const std::string& symbol, std::int64_t when) -> std::optional<SimulatorTick> {
            const auto book = weak.lock();
            return book ? book->select(symbol, when).quote : std::nullopt;
        };
    }
private:
    friend class SimulatorMarketDataBinding;
    struct Event { std::int64_t received; bool status; bool ready; SimulatorTick tick; };
    struct Source {
        std::string symbol;
        std::int64_t max_age;
        bool active;
        bool accepted;
        std::vector<Event> events;
        bool ready = false;
        bool has_status = false;
        std::uint64_t epoch = 0;
        std::string key;
        std::string identity;
        SimulatorSourcePlanEntry spec;
        std::optional<std::uint64_t> instance;
        std::int64_t bound_at_ms = 0;
        std::optional<std::int64_t> unbound_at_ms;
    };
    struct Plan { std::vector<SimulatorSourcePlanEntry> entries; SimulatorSourcePolicy policy; };
    static bool source_bound_at(const Source& source, std::int64_t cutoff) noexcept {
        return source.bound_at_ms <= cutoff;
    }
    static bool source_eligible(const Source& source, std::int64_t cutoff) noexcept {
        return source_bound_at(source, cutoff) &&
            (source.active || (source.unbound_at_ms && cutoff < *source.unbound_at_ms));
    }
    SimulatorQuoteDecision select_source(const Source& source, const SimulatorQuoteRequest& request) const {
        if (!source_eligible(source, request.receive_cutoff_ms) || !source.accepted)
            return {SimulatorQuoteAvailability::NOT_READY, {}};
        bool ready = false;
        std::optional<SimulatorTick> best;
        for (const auto& event : source.events) {
            if (event.received > request.receive_cutoff_ms) break;
            if (event.status) {
                if (!event.ready || !ready) best.reset();
                ready = event.ready;
            } else if (ready && event.tick.timestamp_ms <= request.price_time_ms &&
                       (!best || event.tick.timestamp_ms >= best->timestamp_ms)) best = event.tick;
        }
        if (!ready) return {SimulatorQuoteAvailability::NOT_READY, {}};
        if (!best) return {};
        if (request.price_time_ms - best->timestamp_ms > source.max_age)
            return {SimulatorQuoteAvailability::STALE, {}};
        return {SimulatorQuoteAvailability::VALID, std::move(best)};
    }
    bool owner() const noexcept {
        if (m_owner == std::this_thread::get_id()) return true;
        m_blocked.store(true); return false;
    }
    Source* current(std::uint64_t generation) noexcept {
        if (!owner() || m_blocked || !generation || generation > m_sources.size()) return nullptr;
        auto& source = m_sources[static_cast<std::size_t>(generation - 1)];
        return source.active ? &source : nullptr;
    }
    void fence_generation(std::uint64_t generation) noexcept {
        if (!owner() || !generation || generation > m_sources.size()) return;
        m_sources[static_cast<std::size_t>(generation - 1)].active = false;
    }
    void unbind_impl(std::uint64_t generation, std::int64_t at) noexcept {
        if (!owner() || !generation || generation > m_sources.size()) return;
        auto& source = m_sources[static_cast<std::size_t>(generation - 1)];
        if (!source.active && source.unbound_at_ms) return;
        source.active = false;
        if (!stamp(at)) return;
        source.unbound_at_ms = at;
    }
    bool stamp(std::int64_t value) noexcept {
        if (value < 0 || value < m_last_received) { block(); return false; }
        m_last_received = value; return true;
    }
    bool append(Source& source, Event event) {
        if (m_events == m_max_events) { block(); return false; }
        try { source.events.push_back(std::move(event)); ++m_events; return true; }
        catch (...) { block(); return false; }
    }
    const std::thread::id m_owner;
    const std::size_t m_max_events;
    const std::size_t m_max_bindings;
    mutable std::atomic_bool m_blocked{false};
    std::int64_t m_last_received = 0;
    std::size_t m_events = 0;
    std::vector<Source> m_sources;
    std::map<std::string, std::size_t> m_current;
    std::map<std::string, Plan> m_plans;
};
} // namespace optionx::platforms
#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_BOOK_HPP_INCLUDED
