#include <optionx_cpp/simulator_market_data.hpp>
#include <type_traits>

static_assert(std::is_same_v<optionx::platforms::SimulatorQuoteBook,
                             optionx::platforms::simulator::SimulatorQuoteBook>);
int main() {
    auto quotes = std::make_shared<optionx::platforms::SimulatorQuoteBook>();
    using namespace optionx::platforms;
    for (auto unsupported : {optionx::MarketPriceType::UNKNOWN, optionx::MarketPriceType::LAST}) {
        if (quotes->configure_sources("EURUSD", {{1, "raw", unsupported, 2, 1}},
                                      SimulatorSourcePolicy::PRIMARY_ONLY)) return 3;
    }
    if (!quotes->configure_sources("EURUSD", {{1, "raw", SimulatorPriceSide::REFERENCE, 2, 1},
        {2, "alt", SimulatorPriceSide::REFERENCE, 2, 2}}, SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE)) return 1;
    return quotes->selector()("EURUSD", 0) ||
        quotes->asof_selector()({"EURUSD", 0, 100, {}}) ? 2 : 0;
}
