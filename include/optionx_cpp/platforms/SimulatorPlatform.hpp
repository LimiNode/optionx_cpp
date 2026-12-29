#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_HPP_INCLUDED

/// \file SimulatorPlatform.hpp
/// \brief Finite, credential-free DEMO execution through the standard platform API.

#include <set>
#include <optionx_cpp/config.hpp>
#include <optionx_cpp/lifecycle.hpp>
#include <optionx_cpp/components.hpp>
#include <optionx_cpp/simulator_api.hpp>
#include <optionx_cpp/simulator_market_data.hpp>
#include "common/BaseTradingApi.hpp"
#include "common/BaseTradingPlatform.hpp"
#include "SimulatorPlatform/SimulatorAccountInfo.hpp"

namespace optionx::platforms {

/// \class SimulatorPlatform
/// \brief One manual owner and one immutable account/run. Use a new instance and run ID after shutdown.
class SimulatorPlatform final : public BaseTradingPlatform {
    using Binding = simulator::SimulatorMarketDataBinding;
    using Info = simulator::SimulatorAccountInfo;
    using Request = std::shared_ptr<TradeRequest>;

public:
    SimulatorPlatform();
    ~SimulatorPlatform() noexcept override;
    PlatformType platform_type() const override { return PlatformType::SIMULATOR; }
    bool configure_auth(std::unique_ptr<IAuthData>) override { return false; }

    /// \brief Bind a configured source by index. The host owns the Router and provider loop.
    bool bind_market_data(market_data::MarketDataRouter& router,
                          std::shared_ptr<market_data::BaseMarketDataProvider> provider,
                          std::size_t source = 0);
    /// \brief Detach between checkpoints after draining previously received observations.
    bool unbind_market_data(std::size_t source = 0);

    /// \brief Only manual mode (false) is supported. All configured routes must be bound.
    void run(bool start_worker_thread = true) override;
    void connect(connection_callback_t callback) override;
    void disconnect(connection_callback_t callback) override;
    void process() override;
    /// \brief Drain events before T, then ingress and commands at T, then events due at T.
    bool advance_to(std::int64_t owner_time_ms);
    void shutdown() noexcept override;

    /// \brief True means queued, not reserved or opened. Commands may be posted across threads.
    bool place_trade(std::unique_ptr<TradeRequest> request) override;
    bool fetch_trade_result(TradeResultQuery query, std::unique_ptr<TradeResult> result,
                            trade_result_check_callback_t callback) override;
    using BaseTradingApi::fetch_trade_history;
    bool fetch_trade_history(const TradeHistoryRequest& request, trade_history_callback_t callback) override;

    /// \brief Integer snapshot, including unresolved exposure. Also available after explicit shutdown.
    std::optional<SimulatorAccountSnapshot> account_snapshot() const;
    /// \brief Owner-thread diagnostics. Time never advances from wall-clock timers.
    std::int64_t now_ms() const noexcept { return m_core ? m_core->now_ms() : 0; }
    std::size_t callback_errors() const noexcept {
        return m_callback_errors + (m_core ? m_core->callback_errors() : 0);
    }

protected:
    bool configure_platform(std::unique_ptr<IPlatformConfig> config) override;
    void on_once() override { publish(AccountUpdateStatus::CONNECTED); }
    void on_shutdown() override;

private:
    // Below 2^52 every native unit survives division by a decimal scale and rounding back.
    static constexpr std::int64_t max_balance = (std::int64_t{1} << 52) - 1;
    struct Ingress {
        std::int64_t now = 0;
        std::vector<Binding::Observation> pending;
        bool overflow = false;
        void push(Binding::Observation value);
    };

    const std::thread::id m_owner = std::this_thread::get_id();
    std::shared_ptr<Info> m_info;
    std::shared_ptr<const simulator::SimulatorDtoMapper> m_mapper;
    std::shared_ptr<const simulator::SimulatorPolicySnapshot> m_policy;
    std::int64_t m_account_id = 0;
    std::shared_ptr<simulator::SimulatorQuoteBook> m_book;
    std::shared_ptr<Ingress> m_ingress = std::make_shared<Ingress>();
    std::vector<SimulatorMarketDataConfig> m_sources;
    std::vector<std::unique_ptr<Binding>> m_bindings;
    std::unique_ptr<simulator::SimulatorCore> m_core;
    std::vector<Request> m_requests; // Indexed by core command number minus one.
    std::mutex m_admission;
    std::size_t m_remaining = 0;
    std::set<TradeId> m_trade_ids;
    std::atomic<bool> m_closing{false};
    bool m_in_pass = false;
    bool m_finalizing = false;
    bool m_silent = false;
    std::size_t m_callback_errors = 0;

    bool owner() const noexcept { return m_owner == std::this_thread::get_id(); }
    bool accepting() const noexcept { return m_running.load() && !m_closing.load(); }
    template<class Callback> void invoke(Callback&& callback) noexcept {
        if (m_silent) return;
        try { callback(); }
        catch (...) { ++m_callback_errors; }
    }
    void publish(AccountUpdateStatus status = AccountUpdateStatus::UNKNOWN);
    bool observe(const SimulatorTrade& trade);
    void execute(const Request& request);
    void deliver(const SimulatorTrade& trade);
    void dispatch(const Request& request, const TradeResult& result);
    void fail(const Request& request, TradeErrorCode error);
    std::optional<TradeResult> lookup(const TradeResultQuery& query) const;
    TradeHistoryResult history(const TradeHistoryRequest& request) const;
};

} // namespace optionx::platforms

#include "SimulatorPlatform/SimulatorPlatform.ipp"
#include "SimulatorPlatform/SimulatorTrading.ipp"

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_HPP_INCLUDED
