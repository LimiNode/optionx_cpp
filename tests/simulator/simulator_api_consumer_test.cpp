#include <optionx_cpp/simulator_api.hpp>
#include <type_traits>

#ifdef _MSVC_LANG
static_assert(_MSVC_LANG == 201703L, "Strict C++17 required");
#else
static_assert(__cplusplus == 201703L, "Strict C++17 required");
#endif
static_assert(std::is_same_v<decltype(optionx::TradeRequest{}.account_id), std::int64_t>);
int main() {
    optionx::platforms::SimulatorDtoMapper mapper({"standalone",11,"run-1"},
        {"paper",optionx::CurrencyType::USD,2,100000});
    return mapper.identity(1) ? 0 : 1;
}
