#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_FIXTURE_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_FIXTURE_HPP_INCLUDED

/// \file SimulatorQuoteFixture.hpp
/// \brief Offline replay fixture; not a market-data provider.

#include <stdexcept>

namespace optionx::platforms::simulator {

    /// \class SimulatorQuoteFixture
    /// \brief Owning indexed fixture; equal timestamps use the last input observation.
    class SimulatorQuoteFixture {
    public:
        explicit SimulatorQuoteFixture(std::vector<SimulatorTick> ticks,
                                       std::size_t maximum_ticks = 100000) : m_ticks(std::move(ticks)) {
            if (maximum_ticks == 0 || maximum_ticks > 1000000 || m_ticks.size() > maximum_ticks)
                throw std::invalid_argument("simulator fixture capacity");
            for (std::size_t i = 0; i < m_ticks.size(); ++i) {
                auto& tick = m_ticks[i];
                if (tick.symbol.empty() || tick.symbol.size() > 64 ||
                    tick.timestamp_ms < 0 || tick.price_units <= 0)
                    throw std::invalid_argument("simulator fixture tick");
                tick.observation_id = i + 1;
            }
            std::stable_sort(m_ticks.begin(), m_ticks.end(), [](const auto& a, const auto& b) {
                return std::tie(a.symbol, a.timestamp_ms) < std::tie(b.symbol, b.timestamp_ms);
            });
        }

        /// \brief Latest observation <= event; freshness is checked by the execution owner.
        std::optional<SimulatorTick> latest(const std::string& symbol, std::int64_t event_ms) const {
            auto it = std::upper_bound(m_ticks.begin(), m_ticks.end(),
                std::make_pair(symbol, event_ms), [](const auto& key, const SimulatorTick& tick) {
                    return std::tie(key.first, key.second) < std::tie(tick.symbol, tick.timestamp_ms);
                });
            if (it == m_ticks.begin() || (--it)->symbol != symbol) return std::nullopt;
            return *it;
        }

    private:
        std::vector<SimulatorTick> m_ticks;
    };

} // namespace optionx::platforms::simulator

namespace optionx::platforms {

    using simulator::SimulatorQuoteFixture;

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_QUOTE_FIXTURE_HPP_INCLUDED
