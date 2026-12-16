#include <optionx_cpp/data/simulator.hpp>

#include <type_traits>

int main() {
    using namespace optionx;
    static_assert(std::is_same_v<SimulatorAccountConfig, platforms::SimulatorAccountConfig>);
    static_assert(std::is_same_v<SimulatorPriceSide, MarketPriceType>);
    static_assert(static_cast<int>(MarketPriceType::UNKNOWN) == 0);
    static_assert(static_cast<int>(MarketPriceType::LAST) == 4);
    static_assert(static_cast<int>(MarketPriceType::REFERENCE) == 5);
    static_assert(simulator_price_code(MarketPriceType::BID) == 0);
    static_assert(simulator_price_code(MarketPriceType::ASK) == 1);
    static_assert(simulator_price_code(MarketPriceType::MID) == 2);
    static_assert(simulator_price_code(MarketPriceType::REFERENCE) == 3);
    static_assert(simulator_price_code(MarketPriceType::LAST) < 0);
    static_assert(simulator_price_code(MarketPriceType::UNKNOWN) < 0);
    SimulatorSourcePlanEntry source;
    source.provider_key = 12;
    source.provider_symbol = "X";
    if (source.source_key() != "2:121:X1:31:511:identity-v1") return 1;
    if (std::string(to_str(source.side)) != "REFERENCE") return 2;
    SimulatorPolicy policy;
    return policy.validate() == SimulatorPolicyError::INVALID_CONFIG ? 0 : 3;
}
