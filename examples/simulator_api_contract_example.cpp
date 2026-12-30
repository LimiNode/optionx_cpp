#include <optionx_cpp/simulator_api.hpp>
#include <iostream>

int main() {
    using namespace optionx;
    using namespace optionx::platforms;
    SimulatorPolicy policy;
    policy.defaults.payout_ppm=750000;
    policy.defaults.min_stake_minor=100; policy.defaults.max_stake_minor=10000;
    policy.defaults.max_active_global=2; policy.defaults.max_active_symbol=2;
    policy.allowed_expiry={1,60}; policy.symbols["EURUSD"]={};
    const auto validated=SimulatorPolicySnapshot::create(policy);
    if(!validated) return 1;
    SimulatorAccountConfig account{"paper-account",CurrencyType::USD,2,100000};
    SimulatorDtoMapper mapper({"example-instance",11,"example-run-1"},account);
    SimulatorCore core(account,{0,100,0,8},*validated,
        SimulatorQuoteFixture({{"EURUSD",0,100},{"EURUSD",1000,101}}));
    auto request=std::make_unique<TradeRequest>();
    request->trade_id=1; request->account_id=11;
    request->account_type=AccountType::DEMO; request->currency=CurrencyType::USD;
    request->symbol="EURUSD"; request->option_type=OptionType::SPRINT;
    request->order_type=OrderType::BUY; request->amount=10; request->duration=1;
    bool delivered=false;
    request->add_callback([&delivered](auto original,auto result) {
        delivered=result->trade_id==original->trade_id && result->trade_state==TradeState::WIN;
        std::cout << result->option_hash << " " << to_str(result->trade_state)
                  << " profit=" << result->profit << " balance=" << result->balance << '\n';
    });
    const auto order=mapper.order(*request);
    if(!order) return 2;
    const auto command=core.enqueue(*order,[&](const SimulatorTrade& trade) {
        const auto projected=mapper.result(*request,trade,core.now_ms());
        const auto balance=mapper.balance(core.account());
        if(!projected || !balance) return;
        auto result=std::make_unique<TradeResult>(*projected);
        result->set_balance(*balance);
        request->dispatch_callbacks(request,result);
    });
    if(!command) return 3;
    core.process();
    const auto opened=mapper.result(*request,*core.query(*command),core.now_ms());
    if(!opened || opened->trade_state!=TradeState::OPEN_SUCCESS) return 4;
    core.advance_to(1000);
    const auto waiting=mapper.result(*request,*core.query(*command),core.now_ms());
    if(!waiting || waiting->trade_state!=TradeState::WAITING_CLOSE || delivered) return 5;
    core.advance_to(1100);
    TradeResultQuery query;
    query.trade_id=request->trade_id; query.option_id=opened->option_id; query.option_hash=opened->option_hash;
    if(!mapper.matches(query,*request,*core.query(*command))) return 6;
    core.shutdown();
    return delivered && core.account().balance_minor==100750 ? 0 : 7;
}
