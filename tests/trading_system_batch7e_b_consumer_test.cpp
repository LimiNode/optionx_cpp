#include <optionx_cpp/trading_system.hpp>

int main() {
    optionx::trading_system::RecoveryDiscoveryQuery query;
    query.account_id = 11;
    query.risk_scope_id = 1000;
    query.max_items = 1;
    return query.cursor.has_value() ? 1 : 0;
}
