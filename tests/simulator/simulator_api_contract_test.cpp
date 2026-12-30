#include <gtest/gtest.h>
#include <optionx_cpp/simulator_api.hpp>
#include <set>

namespace {
using namespace optionx;
using namespace optionx::platforms;

SimulatorAccountConfig account() { return {"paper", CurrencyType::USD, 2, 100000}; }
SimulatorDtoMapper mapper() { return {{"instance-1", 11, "run-1"}, account()}; }
TradeRequest request() {
    TradeRequest r;
    r.trade_id = 17; r.account_id = 11; r.account_type = AccountType::DEMO;
    r.currency = CurrencyType::USD; r.option_type = OptionType::SPRINT;
    r.symbol = "EURUSD"; r.order_type = OrderType::BUY; r.amount = 10; r.duration = 1;
    return r;
}
SimulatorPolicySnapshot policy() {
    SimulatorPolicy p;
    p.defaults.payout_ppm = 750000;
    p.defaults.min_stake_minor = 1; p.defaults.max_stake_minor = 100000;
    p.defaults.max_active_global = 4; p.defaults.max_active_symbol = 4;
    p.allowed_expiry = {1, 60}; p.symbols["EURUSD"] = {};
    return *SimulatorPolicySnapshot::create(p);
}
SimulatorCore core(std::vector<SimulatorTick> ticks = {{"EURUSD",0,100},{"EURUSD",1000,101}},
                   SimulatorExecutionConfig config = {0,0,0,8}) {
    return SimulatorCore(account(), config, policy(), SimulatorQuoteFixture(std::move(ticks)));
}

TEST(SimulatorApiContract, InstanceAccountRunAndCommandAreIndependentIdentityDimensions) {
    const auto a = mapper();
    const SimulatorDtoMapper b({"instance-2",11,"run-1"},account());
    const SimulatorDtoMapper c({"instance-1",12,"run-1"},account());
    const SimulatorDtoMapper d({"instance-1",11,"run-2"},account());
    const std::set<std::string> ids = {*a.identity(1),*b.identity(1),*c.identity(1),*d.identity(1),*a.identity(2)};
    EXPECT_EQ(ids.size(),5U);
}
TEST(SimulatorApiContract, IndependentCoresMayReuseLocalCommandButNeverFullPublicIdentity) {
    std::set<std::string> identities;
    for (int scenario=0;scenario<4;++scenario) {
        auto config=account();
        const auto internal_account=scenario==2?12:11;
        if(scenario==2) config.account_id="second-paper";
        SimulatorDtoMapper m({scenario==1?"second-instance":"first-instance",internal_account,
            scenario==3?"second-run":"first-run"},config);
        SimulatorCore c(config,{0,0,0,8},policy(),SimulatorQuoteFixture({{"EURUSD",0,100}}));
        auto r=request(); r.account_id=internal_account;
        const auto id=c.enqueue(*m.order(r)); ASSERT_EQ(id,1U); c.process();
        const auto projected=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(projected);
        EXPECT_EQ(projected->option_id,1); identities.insert(projected->option_hash);
    }
    EXPECT_EQ(identities.size(),4U);
}
TEST(SimulatorApiContract, LengthPrefixedComponentsCannotAliasDelimiterContainingParts) {
    SimulatorDtoMapper a({"one:two",11,"three"},account());
    SimulatorDtoMapper b({"one",11,"two:three"},account());
    EXPECT_NE(a.identity(1),b.identity(1));
    EXPECT_EQ(*mapper().identity(1),"optionx.sim/v1:10:instance-1:11:5:run-1:1");
}
TEST(SimulatorApiContract, NumericIdentityIsCheckedAndNeverHashedOrTruncated) {
    const auto m = mapper();
    const auto maximum = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
    EXPECT_FALSE(m.identity(0)); EXPECT_TRUE(m.identity(maximum)); EXPECT_FALSE(m.identity(maximum+1));
    EXPECT_THROW((SimulatorDtoMapper({"",11,"run"},account())),std::invalid_argument);
    EXPECT_THROW((SimulatorDtoMapper({"instance",0,"run"},account())),std::invalid_argument);
}
TEST(SimulatorApiContract, OrdinaryNativeRequestNormalizesOnceWithoutChangingOriginalDto) {
    auto r = request(); const auto m = mapper();
    const auto order = m.order(r); ASSERT_TRUE(order);
    EXPECT_EQ(order->stake_minor,1000); EXPECT_EQ(order->duration_seconds,1U);
    EXPECT_EQ(r.account_id,11); EXPECT_DOUBLE_EQ(r.amount,10);
    for (int kind=0;kind<8;++kind) {
        auto invalid=r;
        switch(kind) {
        case 0: invalid.account_id=12; break;
        case 1: invalid.account_type=AccountType::REAL; break;
        case 2: invalid.currency=CurrencyType::EUR; break;
        case 3: invalid.option_type=OptionType::CLASSIC; break;
        case 4: invalid.refund=0.1; break;
        case 5: invalid.min_payout=0.7; break;
        case 6: invalid.expiry_time=1000; break;
        case 7: invalid.trade_id=0; break;
        }
        EXPECT_FALSE(m.order(invalid));
    }
}
TEST(SimulatorApiContract, MoneyRejectsFractionalMinorUnitsNonfiniteAndUnsafeMagnitude) {
    auto r=request(); const auto m=mapper();
    for (double bad : {-1.0,0.0,1.001,std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(),1e30}) { r.amount=bad; EXPECT_FALSE(m.order(r)); }
    r.amount=10.01; ASSERT_TRUE(m.order(r)); EXPECT_EQ(m.order(r)->stake_minor,1001);
    auto cfg=account(); cfg.money_decimals=8;
    SimulatorDtoMapper precise({"instance-1",11,"run-1"},cfg);
    r.amount=0.00000001; ASSERT_TRUE(precise.order(r)); EXPECT_EQ(precise.order(r)->stake_minor,1);
    r.amount=0.000000001; EXPECT_FALSE(precise.order(r));
    cfg.money_decimals=0;
    SimulatorDtoMapper integer({"instance-1",11,"run-1"},cfg);
    r.amount=12; EXPECT_EQ(integer.order(r)->stake_minor,12);
    r.amount=12.5; EXPECT_FALSE(integer.order(r));
}
TEST(SimulatorApiContract, QueueAcceptancePendingReservationAndOpeningRemainDifferent) {
    auto c=core({{"EURUSD",100,100}},{100,0,0,8}); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); ASSERT_TRUE(id);
    auto projection=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(projection);
    EXPECT_EQ(projection->trade_state,TradeState::WAITING_OPEN); EXPECT_TRUE(projection->option_hash.empty());
    EXPECT_EQ(c.account().reserved_minor,0);
    c.process(); projection=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(projection);
    EXPECT_EQ(projection->trade_state,TradeState::WAITING_OPEN); EXPECT_FALSE(projection->option_hash.empty());
    EXPECT_EQ(c.account().reserved_minor,1000);
    c.advance_to(100); projection=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(projection);
    EXPECT_EQ(projection->trade_state,TradeState::OPEN_SUCCESS);
    EXPECT_EQ(projection->live_state,TradeState::IN_PROGRESS);
    EXPECT_EQ(c.account().exposure_minor,1000);
}
TEST(SimulatorApiContract, WinLossAndStandoffProjectAuthoritativeNativeProfit) {
    const auto m=mapper(); const auto r=request();
    for (const auto price : {101,99,100}) {
        auto c=core({{"EURUSD",0,100},{"EURUSD",1000,price}});
        const auto id=c.enqueue(*m.order(r)); c.advance_to(1000);
        const auto projection=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(projection);
        EXPECT_EQ(projection->trade_state,price>100?TradeState::WIN:price<100?TradeState::LOSS:TradeState::STANDOFF);
        EXPECT_DOUBLE_EQ(projection->profit,price>100?7.5:price<100?-10:0);
        EXPECT_EQ(projection->platform_type,PlatformType::SIMULATOR);
        EXPECT_EQ(projection->trade_id,17U); EXPECT_EQ(projection->option_id,1);
        EXPECT_DOUBLE_EQ(projection->payout,0.75); EXPECT_EQ(projection->close_date,1000);
        EXPECT_FALSE(projection->has_open_balance()); EXPECT_FALSE(projection->has_close_balance());
    }
}
TEST(SimulatorApiContract, NonUsdAccountKeepsNativeCurrencyAndSellDirection) {
    auto config=account(); config.currency=CurrencyType::EUR;
    SimulatorDtoMapper m({"native-instance",11,"run-1"},config);
    auto r=request(); r.currency=CurrencyType::EUR; r.order_type=OrderType::SELL;
    SimulatorCore c(config,{0,0,0,8},policy(),
        SimulatorQuoteFixture({{"EURUSD",0,100},{"EURUSD",1000,99}}));
    const auto id=c.enqueue(*m.order(r)); ASSERT_TRUE(id); c.advance_to(1000);
    const auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
    EXPECT_EQ(result->currency,CurrencyType::EUR); EXPECT_EQ(result->trade_state,TradeState::WIN);
    EXPECT_DOUBLE_EQ(result->profit,7.5); EXPECT_EQ(c.account().balance_minor,100750);
    EXPECT_DOUBLE_EQ(*m.balance(c.account()),1007.5);
}
TEST(SimulatorApiContract, ResultQueryCannotBypassResponseDelay) {
    auto c=core({{"EURUSD",0,100},{"EURUSD",1000,101}},{0,200,0,8});
    const auto m=mapper(); const auto r=request(); const auto id=c.enqueue(*m.order(r));
    c.advance_to(1000);
    EXPECT_EQ(c.account().balance_minor,100750);
    const auto before=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(before);
    EXPECT_EQ(before->trade_state,TradeState::WAITING_CLOSE); EXPECT_DOUBLE_EQ(before->profit,0);
    EXPECT_DOUBLE_EQ(before->close_price,0);
    c.advance_to(1200);
    const auto after=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(after);
    EXPECT_EQ(after->trade_state,TradeState::WIN); EXPECT_DOUBLE_EQ(after->profit,7.5);
    EXPECT_EQ(after->option_hash,before->option_hash);
}
TEST(SimulatorApiContract, MissingExpiryQuoteIsCheckErrorNotLossOrFailedOpening) {
    auto c=core({{"EURUSD",0,100}}); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); c.advance_to(1000);
    ASSERT_EQ(c.query(*id)->phase,SimulatorTradePhase::UNRESOLVED);
    EXPECT_EQ(c.query(*id)->outcome,TradeState::OPEN_SUCCESS);
    const auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
    EXPECT_EQ(result->trade_state,TradeState::CHECK_ERROR);
    EXPECT_EQ(result->live_state,TradeState::IN_PROGRESS);
    EXPECT_EQ(c.account().exposure_minor,1000); EXPECT_DOUBLE_EQ(result->profit,0);
}
TEST(SimulatorApiContract, FailedOpenPreservesExistingOpenErrorAndReleasesReservation) {
    auto c=core({}); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); c.process();
    const auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
    EXPECT_EQ(result->trade_state,TradeState::OPEN_ERROR);
    EXPECT_EQ(result->error_code,TradeErrorCode::NO_CONNECTION);
    EXPECT_EQ(c.account().exposure_minor,0); EXPECT_EQ(c.account().reserved_minor,0);
}
TEST(SimulatorApiContract, ShutdownBeforeOpeningCancelsButAfterOpeningPreservesUnknownExposure) {
    const auto m=mapper(); const auto r=request();
    for (bool process : {false,true}) {
        auto c=core({{"EURUSD",0,100}},{100,0,100,8});
        const auto id=c.enqueue(*m.order(r)); if(process)c.process(); c.shutdown();
        const auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
        EXPECT_EQ(result->trade_state,TradeState::CANCELED_TRADE); EXPECT_EQ(c.account().reserved_minor,0);
    }
    auto c=core(); const auto id=c.enqueue(*m.order(r)); c.process(); c.shutdown();
    const auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
    EXPECT_EQ(result->trade_state,TradeState::CHECK_ERROR);
    EXPECT_EQ(result->error_code,TradeErrorCode::CLIENT_FORCED_CLOSE); EXPECT_EQ(c.account().exposure_minor,1000);
}
TEST(SimulatorApiContract, FullQueryTupleIsRequiredAndForeignRunCannotMatch) {
    auto c=core(); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); c.process(); const auto trade=*c.query(*id);
    TradeResultQuery q; q.trade_id=r.trade_id; q.option_id=1;
    EXPECT_FALSE(m.matches(q,r,trade)); q.option_hash=*m.identity(1); EXPECT_TRUE(m.matches(q,r,trade));
    SimulatorDtoMapper other({"instance-1",11,"new-run"},account());
    EXPECT_FALSE(other.matches(q,r,trade)); q.option_id=2; EXPECT_FALSE(m.matches(q,r,trade));
    q.option_id=1; q.trade_id=18; EXPECT_FALSE(m.matches(q,r,trade));
}
TEST(SimulatorApiContract, NativeAccountAndOrderMismatchNeverGetsProjected) {
    auto c=core(); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); c.process();
    for(int kind=0;kind<4;++kind) {
        auto trade=*c.query(*id);
        if(kind==0)trade.account_id="other";
        if(kind==1)trade.currency=CurrencyType::EUR;
        if(kind==2)trade.order.stake_minor++;
        if(kind==3)trade.command_id=0;
        EXPECT_FALSE(m.result(r,trade,c.now_ms()));
    }
}
TEST(SimulatorApiContract, LatestBalanceIsOptionalAndRepeatedProjectionCannotChangeLedger) {
    auto c=core(); const auto m=mapper(); const auto r=request();
    const auto id=c.enqueue(*m.order(r)); c.advance_to(1000); const auto before=c.account();
    for(int i=0;i<3;++i) {
        auto result=m.result(r,*c.query(*id),c.now_ms()); ASSERT_TRUE(result);
        EXPECT_FALSE(result->has_balance());
        const auto balance=m.balance(c.account()); ASSERT_TRUE(balance);
        result->set_balance(*balance); EXPECT_DOUBLE_EQ(result->balance,1007.5);
    }
    EXPECT_EQ(c.account().balance_minor,before.balance_minor);
    auto foreign=before; foreign.config.account_id="other"; EXPECT_FALSE(m.balance(foreign));
    auto huge=before; huge.balance_minor=(std::numeric_limits<std::int64_t>::max)();
    EXPECT_FALSE(m.balance(huge));
}
} // namespace
int main(int argc,char** argv) { ::testing::InitGoogleTest(&argc,argv); return RUN_ALL_TESTS(); }
