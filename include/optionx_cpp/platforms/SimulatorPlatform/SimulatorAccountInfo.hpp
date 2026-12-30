#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_ACCOUNT_INFO_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_ACCOUNT_INFO_HPP_INCLUDED

/// \file SimulatorAccountInfo.hpp
/// \brief Immutable read projections of the virtual account and its current policy.

namespace optionx::platforms::simulator {

/// \class SimulatorAccountInfo
/// \brief Publish whole snapshots; readers and retained callback clones never access the core.
class SimulatorAccountInfo final : public BaseAccountInfoData {
public:
    struct View {
        std::shared_ptr<const SimulatorDtoMapper> mapper;
        std::shared_ptr<const SimulatorPolicySnapshot> policy;
        SimulatorAccountSnapshot account;
        std::int64_t account_id = 0;
        std::int64_t timestamp = 0;
        bool connected = false;
    };

    SimulatorAccountInfo() = default;
    SimulatorAccountInfo(const SimulatorAccountInfo& other) : m_view(std::atomic_load(&other.m_view)) {}

    void publish(View view) {
        std::atomic_store(&m_view, std::make_shared<const View>(std::move(view)));
    }

    const PlatformType platform_type() const override { return PlatformType::SIMULATOR; }
    std::unique_ptr<BaseAccountInfoData> clone_unique() const override {
        return std::make_unique<SimulatorAccountInfo>(*this);
    }
    std::shared_ptr<BaseAccountInfoData> clone_shared() const override {
        return std::make_shared<SimulatorAccountInfo>(*this);
    }

    TradingConditionUpdate conditions(const AccountInfoRequest& request) const {
        return resolve(request, std::atomic_load(&m_view));
    }

private:
    using Type = AccountInfoType;
    using Snapshot = std::shared_ptr<const View>;
    Snapshot m_view;

    static bool matches(const AccountInfoRequest& r, const Snapshot& v) {
        return v && (!r.account_id || r.account_id == v->account_id) &&
            (!r.timestamp || r.timestamp == v->timestamp) &&
            (r.account_type == AccountType::UNKNOWN || r.account_type == AccountType::DEMO) &&
            (r.currency == CurrencyType::UNKNOWN || r.currency == v->account.config.currency) &&
            (r.option_type == OptionType::UNKNOWN || r.option_type == OptionType::SPRINT);
    }

    static TradingConditionUpdate resolve(const AccountInfoRequest& r, const Snapshot& v) {
        TradingConditionUpdate update;
        if (!matches(r, v) || !v->connected || r.expiry_time || r.refund != 0) return update;
        update.symbol = r.symbol;
        update.platform_type = PlatformType::SIMULATOR;
        update.account_type = AccountType::DEMO;
        update.currency = v->account.config.currency;
        update.option_type = OptionType::SPRINT;
        update.timestamp = v->timestamp;
        const auto result = v->policy->resolve({r.symbol, r.order_type,
            static_cast<std::uint32_t>(v->timestamp % 86400), r.duration});
        update.tradable = result.error == SimulatorPolicyError::NONE;
        if (*update.tradable) {
            update.payout = static_cast<double>(*result.payout_ppm) / 1000000;
            update.min_amount = v->mapper->decimal(*result.values.min_stake_minor);
            update.max_amount = v->mapper->decimal(*result.values.max_stake_minor);
            update.max_open_trades = result.values.max_active_global;
        }
        return update;
    }

    bool get_info_bool(const AccountInfoRequest& r) const override {
        const auto v = std::atomic_load(&m_view);
        if (!matches(r, v)) return false;
        switch (r.type) {
        case Type::CONNECTION_STATUS: return v->connected;
        case Type::ACCOUNT_TYPE_AVAILABILITY: return r.account_type == AccountType::DEMO;
        case Type::CURRENCY_AVAILABILITY: return r.currency == v->account.config.currency;
        case Type::OPTION_TYPE_AVAILABILITY: return r.option_type == OptionType::SPRINT;
        case Type::ORDER_TYPE_AVAILABILITY: return r.order_type == OrderType::BUY || r.order_type == OrderType::SELL;
        case Type::SYMBOL_AVAILABILITY:
        case Type::DURATION_AVAILABLE: return resolve(r, v).tradable.value_or(false);
        default: return false;
        }
    }

    std::int64_t get_info_int64(const AccountInfoRequest& r) const override {
        const auto v = std::atomic_load(&m_view);
        if (!matches(r, v)) {
            if (r.type == Type::CURRENCY) return static_cast<std::int64_t>(CurrencyType::UNKNOWN);
            if (r.type == Type::ACCOUNT_TYPE) return static_cast<std::int64_t>(AccountType::UNKNOWN);
            return -1;
        }
        switch (r.type) {
        case Type::USER_ID: return v->account_id;
        case Type::PLATFORM_TYPE: return static_cast<std::int64_t>(platform_type());
        case Type::ACCOUNT_TYPE: return static_cast<std::int64_t>(AccountType::DEMO);
        case Type::CURRENCY: return static_cast<std::int64_t>(v->account.config.currency);
        case Type::OPEN_TRADES: return static_cast<std::int64_t>(v->account.open_trades);
        case Type::CONNECTION_STATUS: return v->connected;
        case Type::MAX_TRADES: {
            const auto maximum = resolve(r, v).max_open_trades;
            return maximum ? static_cast<std::int64_t>(*maximum) : -1;
        }
        default: return -1;
        }
    }

    double get_info_f64(const AccountInfoRequest& r) const override {
        const auto v = std::atomic_load(&m_view);
        constexpr auto missing = std::numeric_limits<double>::quiet_NaN();
        if (!matches(r, v)) return missing;
        switch (r.type) {
        case Type::BALANCE: return v->mapper->balance(v->account).value_or(missing);
        case Type::PAYOUT: return resolve(r, v).payout.value_or(missing);
        case Type::MIN_AMOUNT: return resolve(r, v).min_amount.value_or(missing);
        case Type::MAX_AMOUNT: return resolve(r, v).max_amount.value_or(missing);
        default: return missing;
        }
    }

    std::string get_info_str(const AccountInfoRequest& r) const override {
        const auto v = std::atomic_load(&m_view);
        return matches(r, v) && r.type == Type::USER_ID ? std::to_string(v->account_id) : std::string{};
    }
    AccountType get_info_account_type(const AccountInfoRequest& r) const override {
        return matches(r, std::atomic_load(&m_view)) ? AccountType::DEMO : AccountType::UNKNOWN;
    }
    CurrencyType get_info_currency(const AccountInfoRequest& r) const override {
        const auto v = std::atomic_load(&m_view);
        return matches(r, v) ? v->account.config.currency : CurrencyType::UNKNOWN;
    }
};

} // namespace optionx::platforms::simulator

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_ACCOUNT_INFO_HPP_INCLUDED
