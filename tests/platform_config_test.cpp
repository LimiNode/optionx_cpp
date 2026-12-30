#include <gtest/gtest.h>
#include <optionx_cpp/simulator.hpp>
#include <optionx_cpp/platforms.hpp>

#include <type_traits>

namespace {

using namespace optionx;
using namespace optionx::platforms;

static_assert(std::is_same_v<intrade_bar::Config, intrade_bar::AuthData>);
static_assert(std::is_base_of_v<IPlatformConfig, intrade_bar::Config>);
static_assert(std::is_base_of_v<IPlatformConfig, simulator::Config>);
static_assert(!std::is_base_of_v<IAuthData, simulator::Config>);

class OfflineEndpoint final : public BaseTradingPlatform {
public:
    OfflineEndpoint() : BaseTradingPlatform(std::make_shared<intrade_bar::AccountInfoData>()) {}
    PlatformType platform_type() const override { return PlatformType::SIMULATOR; }
    std::string account;
    int accepted = 0;

private:
    bool configure_platform(std::unique_ptr<IPlatformConfig> config) override {
        const auto* typed = dynamic_cast<const simulator::Config*>(config.get());
        if (!typed || typed->account.account_id.empty()) return false;
        account = typed->account.account_id;
        ++accepted;
        return true;
    }
};

class AuthEndpoint final : public BaseTradingPlatform {
public:
    AuthEndpoint() : BaseTradingPlatform(std::make_shared<intrade_bar::AccountInfoData>()) {}
    PlatformType platform_type() const override { return PlatformType::INTRADE_BAR; }
    bool configure_auth(std::unique_ptr<IAuthData> config) override {
        auth = std::move(config);
        return auth != nullptr;
    }
    std::unique_ptr<IAuthData> auth;
};

TEST(PlatformConfig, OfflineAcceptanceWithoutAuthentication) {
    OfflineEndpoint offline;
    BaseTradingPlatform& platform = offline;
    EXPECT_FALSE(platform.configure(nullptr));
    EXPECT_FALSE(platform.configure(std::make_unique<IEndpointConfig>()));
    EXPECT_FALSE(platform.configure(std::make_unique<intrade_bar::Config>()));
    EXPECT_FALSE(platform.configure(std::make_unique<simulator::Config>()));
    auto config = std::make_unique<simulator::Config>();
    config->account.account_id = "offline";
    ASSERT_TRUE(platform.configure(std::move(config)));
    EXPECT_FALSE(config);
    EXPECT_EQ(offline.account, "offline");
    EXPECT_EQ(offline.accepted, 1);
}

TEST(PlatformConfig, AcceptanceDoesNotDispatchAuthentication) {
    AuthEndpoint platform;
    EXPECT_FALSE(platform.configure(std::make_unique<simulator::Config>()));
    auto config = std::make_unique<intrade_bar::Config>();
    int results = 0;
    config->add_callback([&](bool, const std::string&) { ++results; });
    ASSERT_TRUE(platform.configure(std::move(config)));
    ASSERT_NE(platform.auth, nullptr);
    platform.auth->clone_unique()->dispatch_callbacks(false, "copy");
    EXPECT_EQ(results, 0);
    platform.auth->dispatch_callbacks(false, "test observation");
    EXPECT_EQ(results, 1);
}

TEST(PlatformConfig, UnoverriddenCallbacksArePerEndpoint) {
    int a = 0;
    int b = 0;
    OfflineEndpoint first;
    first.on_trade_id() = [] { return 11u; };
    first.on_trade_result() = [&](auto, auto) { ++a; };
    {
        OfflineEndpoint second;
        EXPECT_FALSE(second.on_trade_id());
        EXPECT_FALSE(second.on_trade_result());
        second.on_trade_id() = [] { return 22u; };
        second.on_trade_result() = [&](auto, auto) { ++b; };
        EXPECT_EQ(first.on_trade_id()(), 11u);
        EXPECT_EQ(second.on_trade_id()(), 22u);
        second.on_trade_result()(nullptr, nullptr);
    }
    first.on_trade_result()(nullptr, nullptr);
    EXPECT_EQ(first.on_trade_id()(), 11u);
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
