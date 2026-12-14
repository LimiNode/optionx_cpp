#include <optionx_cpp/trading_system.hpp>
#include <type_traits>
static_assert(!std::is_copy_constructible<optionx::trading_system::TradingSystemStorage>::value,
              "storage owns its environment");
int main() {
    using namespace optionx::trading_system;
    static_assert(notification_max_bytes == 16384, "versioned envelope budget");
    static_assert(notification_page_max_items == 64, "bounded page contract");
    ProjectionReceipt receipt;
    return receipt.target_revision == 0 ? 0 : 1;
}
