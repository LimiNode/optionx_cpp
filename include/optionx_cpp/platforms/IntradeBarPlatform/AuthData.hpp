#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_INTRADE_BAR_PLATFORM_AUTH_DATA_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_INTRADE_BAR_PLATFORM_AUTH_DATA_HPP_INCLUDED

/// \file AuthData.hpp
/// \brief Contains the AuthData class for Intrade Bar platform authorization.

namespace optionx::platforms::intrade_bar {

    /// \class AuthData
    /// \brief Represents authorization data for the Intrade Bar platform.
    class AuthData : public IAuthData {
    public:
        using json = nlohmann::json;
        
        AccountType account_type = AccountType::UNKNOWN;  ///< Account type, if supported.
        CurrencyType currency    = CurrencyType::UNKNOWN; ///< Account currency, if supported.
        std::string email;                         ///< Email for email/password authentication.
        std::string password;                      ///< Password for email/password authentication.
        std::string user_id;                       ///< Username for user/token authentication.
        std::string token;                         ///< Token for user/token authentication.
        std::string user_agent;                    ///< User agent string for HTTP requests.
        std::string accept_language;               ///< Accepted languages for HTTP requests.
        std::string host;                          ///< Host URL for the Intrade Bar platform.
        std::string proxy_server;                  ///< Proxy address in <ip:port> format.
        std::string proxy_auth;                    ///< Proxy authentication in <username:password> format.
        kurlyk::ProxyType proxy_type;              ///< Proxy type (e.g., HTTP, SOCKS).
        AuthMethod auth_method = AuthMethod::NONE; ///< Authentication method used.
        bool auto_find_domain  = false;            ///< Whether to perform automatic domain discovery.
        int domain_index_min   = 0;                ///< Minimum domain index to scan (negative excludes intrade.bar).
        int domain_index_max   = 1000;             ///< Maximum domain index to scan (e.g., intrade1000.bar).
        int64_t balance_check_period_ms = time_shield::MS_PER_15_MIN; ///< Connected balance polling period.
        int64_t disconnected_domain_retry_period_ms = time_shield::MS_PER_15_SEC; ///< Disconnected host/domain recovery period.
        int64_t settings_switch_retry_timeout_ms = time_shield::MS_PER_10_MIN; ///< Max time to retry broker settings switches.
        int64_t settings_switch_retry_delay_ms = time_shield::MS_PER_15_SEC; ///< Fallback retry delay for settings switches.
        int64_t settings_switch_active_trade_buffer_ms = time_shield::MS_PER_5_SEC; ///< Delay after active trade close before retry.
        int64_t active_trades_close_buffer_ms = time_shield::MS_PER_SEC; ///< Delay after broker close time before reducing snapshot open trades.
        int64_t active_trades_sync_period_ms = time_shield::MS_PER_15_SEC; ///< Delayed refresh period for uncertain active-trades snapshots.
        int64_t order_interval_ms = 1000; ///< Minimum delay between broker order requests.
        TradeHistorySource trade_history_source = TradeHistorySource::CSV; ///< Source used for closed trade history requests.

        AuthData() :
            user_agent(OPTIONX_DEFAULT_BROWSER_USER_AGENT),
            accept_language(OPTIONX_DEFAULT_ACCEPT_LANGUAGE),
            host("https://intrade.bar"),
            proxy_type(::kurlyk::ProxyType::PROXY_HTTP) {
        }

        virtual ~AuthData() = default;

        /// \brief Sets authorization data using email and password.
        /// \param email Email address.
        /// \param password Password.
        void set_email_password(const std::string& email, const std::string& password) {
            this->email = email;
            this->password = password;
            auth_method = AuthMethod::EMAIL_PASSWORD;
        }

        /// \brief Sets authorization data using username and token.
        /// \param user_id User ID.
        /// \param token Token.
        void set_user_token(const std::string& user_id, const std::string& token) {
            this->user_id = user_id;
            this->token = token;
            auth_method = AuthMethod::USER_TOKEN;
        }

        /// \brief Sets the proxy server address.
        /// \param ip Proxy server IP address.
        /// \param port Proxy server port.
        void set_proxy(const std::string& ip, int port) {
            proxy_server = ip + ":" + std::to_string(port);
        }

        /// \brief Sets the proxy server address with authentication details.
        /// \param ip Proxy server IP address.
        /// \param port Proxy server port.
        /// \param username Proxy username.
        /// \param password Proxy password.
        /// \param type Proxy type.
        void set_proxy(
                const std::string& ip,
                int port,
                const std::string& username,
                const std::string& password,
                kurlyk::ProxyType type = kurlyk::ProxyType::PROXY_HTTP) {
            set_proxy(ip, port);
            set_proxy_auth(username, password);
            proxy_type = type;
        }

        /// \brief Sets proxy authentication credentials.
        /// \param username Proxy username.
        /// \param password Proxy password.
        void set_proxy_auth(
                const std::string& username,
                const std::string& password) {
            proxy_auth = username + ":" + password;
        }

        /// \brief Serializes authorization data to a JSON object.
        /// \param j JSON object to populate.
        /// \return True if serialization was successful, false otherwise.
        void to_json(nlohmann::json& j) const override {
            try {
                if (auth_method == AuthMethod::EMAIL_PASSWORD) {
                    j["email"] = email;
                    j["password"] = password;
                } else
                if (auth_method == AuthMethod::USER_TOKEN) {
                    j["user_id"] = user_id;
                    j["token"] = token;
                } else {
                    return;
                }
                j["host"] = host;
                j["user_agent"] = user_agent;
                j["accept_language"] = accept_language;
                j["proxy_server"] = proxy_server;
                j["proxy_auth"] = proxy_auth;
                j["proxy_type"] = optionx::to_str(proxy_type);
                j["account_type"] = optionx::to_str(account_type);
                j["currency"] = optionx::to_str(currency);
                j["auto_find_domain"] = auto_find_domain;
                j["domain_index_min"] = domain_index_min;
                j["domain_index_max"] = domain_index_max;
                j["balance_check_period_ms"] = balance_check_period_ms;
                j["disconnected_domain_retry_period_ms"] = disconnected_domain_retry_period_ms;
                j["settings_switch_retry_timeout_ms"] = settings_switch_retry_timeout_ms;
                j["settings_switch_retry_delay_ms"] = settings_switch_retry_delay_ms;
                j["settings_switch_active_trade_buffer_ms"] = settings_switch_active_trade_buffer_ms;
                j["active_trades_close_buffer_ms"] = active_trades_close_buffer_ms;
                j["active_trades_sync_period_ms"] = active_trades_sync_period_ms;
                j["order_interval_ms"] = order_interval_ms;
                j["trade_history_source"] = trade_history_source_to_string(trade_history_source);
            } catch (const std::exception& ex) {
                LOGIT_ERROR(ex);
            }
        }

        /// \brief Deserializes JSON data into authorization data.
        /// \param j JSON object to parse.
        /// \return True if deserialization was successful, false otherwise.
        void from_json(const nlohmann::json& j) override {
            try {
                if (j.contains("email") && j.contains("password")) {
                    email = j.at("email").get<std::string>();
                    password = j.at("password").get<std::string>();
                    auth_method = AuthMethod::EMAIL_PASSWORD;
                } else if (j.contains("user_id") && j.contains("token")) {
                    user_id = j.at("user_id").get<std::string>();
                    token = j.at("token").get<std::string>();
                    auth_method = AuthMethod::USER_TOKEN;
                } else {
                    auth_method = AuthMethod::NONE;
                    return;
                }
                host = j.value("host", host);
                user_agent = j.value("user_agent", user_agent);
                accept_language = j.value("accept_language", accept_language);
                proxy_server = j.value("proxy_server", proxy_server);
                proxy_auth   = j.value("proxy_auth", proxy_auth);
                proxy_type   = to_enum<kurlyk::ProxyType>(j.value("proxy_type", "HTTP"));
                account_type = to_enum<AccountType>(j.value("account_type", "UNKNOWN"));
                currency = to_enum<CurrencyType>(j.value("currency", "UNKNOWN"));
                auto_find_domain = j.value("auto_find_domain", auto_find_domain);
                domain_index_min = j.value("domain_index_min", domain_index_min);
                domain_index_max = j.value("domain_index_max", domain_index_max);
                balance_check_period_ms = j.value("balance_check_period_ms", balance_check_period_ms);
                disconnected_domain_retry_period_ms = j.value(
                    "disconnected_domain_retry_period_ms",
                    disconnected_domain_retry_period_ms);
                settings_switch_retry_timeout_ms = j.value(
                    "settings_switch_retry_timeout_ms",
                    settings_switch_retry_timeout_ms);
                settings_switch_retry_delay_ms = j.value(
                    "settings_switch_retry_delay_ms",
                    settings_switch_retry_delay_ms);
                settings_switch_active_trade_buffer_ms = j.value(
                    "settings_switch_active_trade_buffer_ms",
                    settings_switch_active_trade_buffer_ms);
                active_trades_close_buffer_ms = j.value(
                    "active_trades_close_buffer_ms",
                    active_trades_close_buffer_ms);
                active_trades_sync_period_ms = j.value(
                    "active_trades_sync_period_ms",
                    active_trades_sync_period_ms);
                order_interval_ms = j.value(
                    "order_interval_ms",
                    order_interval_ms);
                trade_history_source = trade_history_source_from_string(
                    j.value("trade_history_source", trade_history_source_to_string(trade_history_source)),
                    trade_history_source);
            } catch (const std::exception& ex) {
                LOGIT_ERROR(ex);
            }
        }

        /// \brief Validates the authorization data with detailed error message.
        /// \return A pair where the first element is true if data is valid, and the second element contains an error message in case of failure.
        std::pair<bool, std::string> validate() const override {
            // If auto domain discovery is disabled, host must be explicitly specified
            if (!auto_find_domain && host.empty()) {
                return { false, "Host is empty and auto_find_domain is disabled" };
            }

            // If auto domain discovery is enabled, the index range must be valid
            if (auto_find_domain && domain_index_min > domain_index_max) {
                return { false, "Invalid domain index range: min > max" };
            }
            if (balance_check_period_ms <= 0) {
                return { false, "Balance check period must be positive" };
            }
            if (disconnected_domain_retry_period_ms <= 0) {
                return { false, "Disconnected domain retry period must be positive" };
            }
            if (settings_switch_retry_timeout_ms <= 0) {
                return { false, "Settings switch retry timeout must be positive" };
            }
            if (settings_switch_retry_delay_ms <= 0) {
                return { false, "Settings switch retry delay must be positive" };
            }
            if (settings_switch_active_trade_buffer_ms < 0) {
                return { false, "Settings switch active trade buffer must be non-negative" };
            }
            if (active_trades_close_buffer_ms < 0) {
                return { false, "Active trades close buffer must be non-negative" };
            }
            if (active_trades_sync_period_ms <= 0) {
                return { false, "Active trades sync period must be positive" };
            }
            if (order_interval_ms < 0) {
                return { false, "Order interval must be non-negative" };
            }

            // Validate required fields based on selected authentication method
            if (auth_method == AuthMethod::EMAIL_PASSWORD) {
                if (email.empty())
                    return { false, "Email is empty" };
                if (password.empty())
                    return { false, "Password is empty" };
            } else 
            if (auth_method == AuthMethod::USER_TOKEN) {
                if (user_id.empty())
                    return { false, "User ID is empty" };
                if (token.empty())
                    return { false, "Token is empty" };
            } else {
                return { false, "Authentication method is not set" };
            }
            return { true, std::string() };
        }

        /// \brief Clones the authorization data instance to a unique pointer.
        /// \return Unique pointer to a cloned IAuthData instance.
        std::unique_ptr<IAuthData> clone_unique() const override {
            return std::make_unique<AuthData>(*this);
        }

        /// \brief Clones the authorization data instance to a shared pointer.
        /// \return Shared pointer to a cloned IAuthData instance.
        std::shared_ptr<IAuthData> clone_shared() const override {
            return std::make_shared<AuthData>(*this);
        }

        /// \brief Returns the platform type.
        /// \return Platform type identifier (`PlatformType::INTRADE_BAR`).
        PlatformType platform_type() const override {
            return PlatformType::INTRADE_BAR;
        }
    }; // AuthData

    /// \brief Standard platform configuration name; AuthData remains source compatible.
    using Config = AuthData;

} // namespace optionx::platforms::intrade_bar

#endif // OPTIONX_HEADER_PLATFORMS_INTRADE_BAR_PLATFORM_AUTH_DATA_HPP_INCLUDED
