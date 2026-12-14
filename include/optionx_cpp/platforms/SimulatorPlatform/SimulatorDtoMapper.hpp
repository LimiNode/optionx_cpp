#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_DTO_MAPPER_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_DTO_MAPPER_HPP_INCLUDED

/// \file SimulatorDtoMapper.hpp
/// \brief Pure SIM-4A boundary prototype; never mutates the core ledger or dispatches callbacks.

namespace optionx::platforms {

/// \brief Host-assigned persistent identities; a new scenario requires a new run ID.
struct SimulatorIdentityScope {
    std::string instance_id;
    std::int64_t account_id = 0;
    std::string run_id;
};

/// \class SimulatorDtoMapper
/// \brief Checked native-money and identity projection through the existing trading DTOs.
class SimulatorDtoMapper {
public:
    SimulatorDtoMapper(SimulatorIdentityScope scope, SimulatorAccountConfig account)
        : m_scope(std::move(scope)), m_account(std::move(account)) {
        if (!component(m_scope.instance_id, 128) || !component(m_scope.run_id, 128) ||
            m_scope.account_id <= 0 || !component(m_account.account_id, 64) ||
            m_account.money_decimals > 8 || m_account.initial_balance_minor < 0 ||
            m_account.currency < CurrencyType::USD || m_account.currency > CurrencyType::KZT)
            throw std::invalid_argument("simulator DTO identity/account configuration");
    }

    /// \brief Full tuple identity, independent of local list position and string hashes.
    std::optional<std::string> identity(std::uint64_t command) const {
        if (command == 0 || command > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
            return std::nullopt;
        return "optionx.sim/v1:" + part(m_scope.instance_id) + ":" +
            std::to_string(m_scope.account_id) + ":" + part(m_scope.run_id) + ":" + std::to_string(command);
    }

    /// \brief Exact decimal-grid input only; policy/quote eligibility still belongs to the core.
    std::optional<SimulatorOrder> order(const TradeRequest& request) const {
        if (request.trade_id == 0 || request.account_id != m_scope.account_id ||
            request.account_type != AccountType::DEMO || request.currency != m_account.currency ||
            request.option_type != OptionType::SPRINT || request.expiry_time != 0 || request.duration == 0 ||
            (request.order_type != OrderType::BUY && request.order_type != OrderType::SELL) ||
            !component(request.symbol, 64) || request.refund != 0 || request.min_payout != 0)
            return std::nullopt;
        const auto units = minor(request.amount);
        if (!units || *units <= 0) return std::nullopt;
        return SimulatorOrder{request.symbol, request.order_type, *units, request.duration};
    }

    /// \brief Projects a core-owned snapshot at owner time; absence means incompatible/unrepresentable data.
    std::optional<TradeResult> result(const TradeRequest& request, const SimulatorTrade& trade,
                                      std::int64_t owner_now_ms) const {
        if (!bound(request, trade) || owner_now_ms < trade.received_ms || trade.received_ms < 0)
            return std::nullopt;
        TradeResult output;
        output.trade_id = request.trade_id;
        output.platform_type = PlatformType::SIMULATOR;
        output.account_type = AccountType::DEMO;
        output.currency = m_account.currency;
        const auto amount = decimal(trade.order.stake_minor);
        if (!amount) return std::nullopt;
        output.amount = *amount;
        output.place_date = output.send_date = trade.received_ms;
        output.error_code = trade.error;
        if (!trade.virtual_trade_id.empty()) {
            output.option_hash = *identity(trade.command_id);
            output.option_id = static_cast<std::int64_t>(trade.command_id);
        }
        if (trade.open_ms) {
            if (*trade.open_ms < trade.received_ms || *trade.open_ms > owner_now_ms || !trade.open_quote || !trade.expiry_ms)
                return std::nullopt;
            output.open_date = *trade.open_ms;
            output.close_date = *trade.expiry_ms;
            output.delay = *trade.open_ms - trade.received_ms;
            const auto price = quote_price(*trade.open_quote);
            if (!price) return std::nullopt;
            output.open_price = *price;
        }
        if (trade.payout_ppm) output.payout = static_cast<double>(*trade.payout_ppm) / 1000000;
        using Phase = SimulatorTradePhase;
        const bool delivered = trade.callback_ms && *trade.callback_ms <= owner_now_ms;
        switch (trade.phase) {
        case Phase::QUEUED: case Phase::PENDING:
            output.trade_state = output.live_state = TradeState::WAITING_OPEN;
            break;
        case Phase::OPEN:
            output.trade_state = TradeState::OPEN_SUCCESS;
            output.live_state = TradeState::IN_PROGRESS;
            break;
        case Phase::FAILED_OPEN:
            output.trade_state = output.live_state = TradeState::OPEN_ERROR;
            break;
        case Phase::CANCELED:
            output.trade_state = output.live_state = TradeState::CANCELED_TRADE;
            break;
        case Phase::SETTLED: case Phase::UNRESOLVED:
            if (!trade.open_ms || output.option_hash.empty()) return std::nullopt;
            if (!delivered) {
                output.trade_state = TradeState::WAITING_CLOSE;
                output.live_state = TradeState::IN_PROGRESS;
            } else if (trade.phase == Phase::UNRESOLVED) {
                output.trade_state = TradeState::CHECK_ERROR;
                output.live_state = TradeState::IN_PROGRESS;
                output.error_code = trade.unresolved_reason == SimulatorUnresolvedReason::SHUTDOWN
                    ? TradeErrorCode::CLIENT_FORCED_CLOSE : TradeErrorCode::NO_CONNECTION;
                output.error_desc = "Simulator opened trade has no confirmed financial outcome";
            } else {
                if (!trade.net_profit_minor || !trade.close_quote || !trade.settlement_ms ||
                    (trade.outcome != TradeState::WIN && trade.outcome != TradeState::LOSS && trade.outcome != TradeState::STANDOFF))
                    return std::nullopt;
                const auto profit = decimal(*trade.net_profit_minor);
                const auto price = quote_price(*trade.close_quote);
                if (!profit || !price) return std::nullopt;
                output.profit = *profit;
                output.close_price = *price;
                output.trade_state = output.live_state = trade.outcome;
            }
            break;
        default: return std::nullopt;
        }
        return output;
    }

    /// \brief Numeric-only queries are deliberately insufficient across independent runs.
    bool matches(const TradeResultQuery& query, const TradeRequest& request, const SimulatorTrade& trade) const {
        const auto id = identity(trade.command_id);
        return id && bound(request, trade) && !trade.virtual_trade_id.empty() && query.option_hash == *id &&
            (query.option_id == 0 || query.option_id == static_cast<std::int64_t>(trade.command_id)) &&
            (query.trade_id == 0 || query.trade_id == request.trade_id);
    }

    /// \brief Latest ledger projection only; historical open/close balances are not fabricated.
    std::optional<double> balance(const SimulatorAccountSnapshot& account) const {
        if (account.config.account_id != m_account.account_id || account.config.currency != m_account.currency ||
            account.config.money_decimals != m_account.money_decimals) return std::nullopt;
        return decimal(account.balance_minor);
    }

private:
    const SimulatorIdentityScope m_scope;
    const SimulatorAccountConfig m_account;
    static constexpr std::int64_t max_units = 9007199254740991LL;

    static bool component(const std::string& value, std::size_t limit) {
        return !value.empty() && value.size() <= limit &&
            std::all_of(value.begin(), value.end(), [](unsigned char c) { return c >= 32 && c <= 126; });
    }
    static std::string part(const std::string& value) { return std::to_string(value.size()) + ":" + value; }
    std::int64_t scale() const {
        std::int64_t value = 1;
        for (std::uint32_t i = 0; i < m_account.money_decimals; ++i) value *= 10;
        return value;
    }
    std::optional<std::int64_t> minor(double value) const {
        if (!std::isfinite(value)) return std::nullopt;
        char buffer[64];
        const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value,
            std::chars_format::fixed, static_cast<int>(m_account.money_decimals));
        if (converted.ec != std::errc{}) return std::nullopt;
        const bool negative = buffer[0] == '-';
        std::int64_t units = 0;
        for (const char* p = buffer + (negative ? 1 : 0); p != converted.ptr; ++p) {
            if (*p == '.') continue;
            const auto digit = *p - '0';
            if (digit < 0 || digit > 9 || units > (max_units - digit) / 10) return std::nullopt;
            units = units * 10 + digit;
        }
        if (negative) units = -units;
        return static_cast<double>(units) / scale() == value ? std::optional<std::int64_t>(units) : std::nullopt;
    }
    std::optional<double> decimal(std::int64_t units) const {
        if (units < -max_units || units > max_units) return std::nullopt;
        const auto value = static_cast<double>(units) / scale();
        const auto checked = minor(value);
        return checked && *checked == units ? std::optional<double>(value) : std::nullopt;
    }
    static std::optional<double> quote_price(const SimulatorTick& quote) {
        if (quote.price_units <= 0 || quote.price_decimals > 8) return std::nullopt;
        double divisor = 1;
        for (std::uint32_t i = 0; i < quote.price_decimals; ++i) divisor *= 10;
        return static_cast<double>(quote.price_units) / divisor;
    }
    bool bound(const TradeRequest& request, const SimulatorTrade& trade) const {
        const auto normalized = order(request);
        return normalized && identity(trade.command_id) && trade.account_id == m_account.account_id &&
            (trade.virtual_trade_id.empty() || trade.virtual_trade_id ==
                "sim/" + m_account.account_id + "/" + std::to_string(trade.command_id)) &&
            trade.currency == m_account.currency && normalized->symbol == trade.order.symbol &&
            normalized->direction == trade.order.direction && normalized->stake_minor == trade.order.stake_minor &&
            normalized->duration_seconds == trade.order.duration_seconds;
    }
};
} // namespace optionx::platforms
#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_DTO_MAPPER_HPP_INCLUDED
