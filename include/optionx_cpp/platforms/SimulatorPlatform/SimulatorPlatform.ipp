#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_PLATFORM_IPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_PLATFORM_IPP_INCLUDED

/// \file SimulatorPlatform.ipp
/// \brief Manual checkpoint, account publication and scoped Router lifetime.

namespace optionx::platforms {

inline SimulatorPlatform::SimulatorPlatform()
    : BaseTradingPlatform(std::make_shared<Info>()),
      m_info(std::static_pointer_cast<Info>(m_account_info)) {}

inline SimulatorPlatform::~SimulatorPlatform() noexcept {
    // Explicit shutdown delivers completions. Never call back into a retiring host.
    m_silent = true;
    shutdown();
}

inline bool SimulatorPlatform::configure_platform(std::unique_ptr<IPlatformConfig> config) {
    auto* settings = dynamic_cast<simulator::Config*>(config.get());
    if (!owner() || !settings || m_core || m_closing || settings->sources.size() > 64) return false;
    auto policy = simulator::SimulatorPolicySnapshot::create(std::move(settings->policy));
    if (!policy) return false;
    try {
        auto mapper = std::make_shared<simulator::SimulatorDtoMapper>(settings->identity, settings->account);
        auto book = std::make_shared<simulator::SimulatorQuoteBook>();
        std::map<std::string, std::vector<SimulatorSourcePlanEntry>> plans;
        std::set<std::string> single;
        for (const auto& source : settings->sources) {
            if (!source.provider_key || source.provider_symbol.empty() || source.provider_symbol.size() > 64 ||
                source.simulator_symbol.empty() || source.simulator_symbol.size() > 64 ||
                simulator_price_code(source.price_side) < 0 || source.price_decimals > 8 ||
                source.max_quote_age_ms < 0 || source.compatibility_profile != "identity-v1") return false;
            if (source.source_priority) {
                plans[source.simulator_symbol].push_back({source.provider_key.value(), source.provider_symbol,
                    source.price_side, source.price_decimals, *source.source_priority, source.compatibility_profile});
            } else if (!single.insert(source.simulator_symbol).second) return false;
        }
        for (auto& plan : plans) {
            if (single.count(plan.first) || !book->configure_sources(plan.first, std::move(plan.second))) return false;
        }
        auto core = std::make_unique<simulator::SimulatorCore>(settings->account, settings->execution,
            *policy, book->asof_selector(), 0, max_balance);
        m_bindings.resize(settings->sources.size());
        m_requests.reserve(settings->execution.max_records);
        m_policy = std::make_shared<const simulator::SimulatorPolicySnapshot>(std::move(*policy));
        m_mapper = std::move(mapper);
        m_account_id = settings->identity.account_id;
        m_sources = std::move(settings->sources);
        m_remaining = settings->execution.max_records;
        m_book = std::move(book);
        m_core = std::move(core);
        publish();
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
}

inline void SimulatorPlatform::Ingress::push(Binding::Observation value) {
    if (pending.size() == 4096) overflow = true;
    else pending.push_back(std::move(value));
}

inline bool SimulatorPlatform::bind_market_data(
        market_data::MarketDataRouter& router, std::shared_ptr<market_data::BaseMarketDataProvider> provider,
        std::size_t source) {
    if (!owner() || m_in_pass || m_closing || source >= m_bindings.size() || m_bindings[source]) return false;
    try {
        auto binding = std::make_unique<Binding>(router, std::move(provider), m_book, m_sources[source],
            [input = m_ingress] { return input->now; },
            [input = m_ingress](Binding::Observation value) { input->push(std::move(value)); });
        if (m_closing) return false;
        m_bindings[source] = std::move(binding);
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::runtime_error&) {
        return false;
    }
}

inline bool SimulatorPlatform::unbind_market_data(std::size_t source) {
    if (!owner() || m_in_pass || m_closing || source >= m_bindings.size() ||
        !m_bindings[source] || !m_ingress->pending.empty()) return false;
    auto binding = std::move(m_bindings[source]);
    binding->shutdown();
    return true;
}

inline void SimulatorPlatform::run(bool start_worker_thread) {
    if (!owner() || start_worker_thread || !m_core || m_running || m_closing ||
        std::any_of(m_bindings.begin(), m_bindings.end(), [](const auto& binding) { return !binding; })) return;
    BaseTradingPlatform::run(false);
    if (m_running) publish();
}

inline void SimulatorPlatform::connect(connection_callback_t callback) {
    const bool ready = accepting();
    if (callback) invoke([&] { callback({ready, ready ? "" : "Simulator requires run(false)"}); });
}

inline void SimulatorPlatform::disconnect(connection_callback_t callback) {
    shutdown();
    if (callback) invoke([&] { callback({true, {}}); });
}

inline void SimulatorPlatform::process() {
    if (owner()) advance_to(now_ms());
}

inline bool SimulatorPlatform::advance_to(std::int64_t time_ms) {
    if (!owner() || m_in_pass || !m_core || time_ms < now_ms()) return false;
    if (m_closing) { shutdown(); return false; }
    if (!m_running) return false;
    m_in_pass = true;
    try {
        // Freeze both input streams before an earlier event can call back into the host.
        std::vector<Binding::Observation> observations;
        observations.swap(m_ingress->pending);
        const bool overflow = std::exchange(m_ingress->overflow, false);
        const auto observer = [this](const SimulatorTrade& trade) { return observe(trade); };
        m_task_manager.process_with_checkpoint([&] {
            m_core->advance_checkpoint(time_ms, false, observer);
            if (m_closing) return;
            m_ingress->now = time_ms;
            if (overflow) m_book->block();
            else for (auto& value : observations) value.apply(*m_book, time_ms);
            publish();
        });
        if (!m_closing) m_core->advance_checkpoint(time_ms, true, observer);
    } catch (...) {
        m_in_pass = false;
        shutdown();
        throw;
    }
    m_in_pass = false;
    if (m_closing) shutdown();
    return true;
}

inline void SimulatorPlatform::publish(AccountUpdateStatus status) {
    m_info->publish({m_mapper, m_policy, m_core->account(), m_account_id, now_ms() / 1000, accepting()});
    if (status != AccountUpdateStatus::UNKNOWN) {
        invoke([&] { m_event_bus.notify(events::AccountInfoUpdateEvent(m_info->clone_shared(), status, m_account_id)); });
    }
}

inline std::optional<SimulatorAccountSnapshot> SimulatorPlatform::account_snapshot() const {
    if (!owner() || !m_core) return {};
    return m_core->account();
}

inline bool SimulatorPlatform::observe(const SimulatorTrade& trade) {
    if (trade.phase == SimulatorTradePhase::OPEN) {
        publish(AccountUpdateStatus::OPEN_TRADES_CHANGED);
        deliver(trade);
    } else if (trade.phase == SimulatorTradePhase::SETTLED && !trade.callback_ms) {
        publish(AccountUpdateStatus::BALANCE_UPDATED);
    } else if (!trade.callback_ms) {
        publish();
    }
    return !m_closing;
}

inline void SimulatorPlatform::shutdown() noexcept {
    if (!m_closing.exchange(true)) m_task_manager.request_shutdown();
    if ((!owner() && !m_silent) || m_in_pass || m_finalizing || is_stopped()) return;
    m_finalizing = true;
    m_ingress->now = now_ms();
    m_bindings.clear();
    m_ingress->pending.clear();
    BaseTradingPlatform::shutdown();
}

inline void SimulatorPlatform::on_shutdown() {
    if (!m_core) return;
    m_core->shutdown();
    publish(AccountUpdateStatus::DISCONNECTED);
}

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_PLATFORM_IPP_INCLUDED
