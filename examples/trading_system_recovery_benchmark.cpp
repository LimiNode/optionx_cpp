#include <optionx_cpp/trading_system.hpp>
#include <chrono>
#include <iostream>
#include <filesystem>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace ts = optionx::trading_system;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

void checked(const ts::StorageResult& value) {
    if (!value.succeeded()) throw std::runtime_error(value.message);
}
template<class T> T read(const ts::StorageReadResult<T>& value) {
    if (!value.found()) throw std::runtime_error(value.message);
    return *value.value;
}
ts::MoneyAmount usd(std::int64_t units) { return {units, 2, optionx::CurrencyType::USD}; }
Json memory() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS p{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &p, sizeof(p))) throw std::runtime_error("process memory query failed");
    return {{"working_set_bytes", p.WorkingSetSize}, {"peak_working_set_bytes", p.PeakWorkingSetSize}};
#else
    rusage p{};
    if (getrusage(RUSAGE_SELF, &p)) throw std::runtime_error("process memory query failed");
    return {{"peak_working_set_bytes", static_cast<std::uint64_t>(p.ru_maxrss) * 1024}};
#endif
}
void operation(ts::TradingSystemStorage::UnitOfWork& u, ts::ExecutionOperationRecord value, bool complete) {
    const std::vector<ts::ExecutionOperationState> states = complete
        ? std::vector<ts::ExecutionOperationState>{ts::ExecutionOperationState::PREPARED,
            ts::ExecutionOperationState::SUBMISSION_STARTED, ts::ExecutionOperationState::BROKER_ACCEPTED,
            ts::ExecutionOperationState::SETTLED}
        : std::vector<ts::ExecutionOperationState>{ts::ExecutionOperationState::PREPARED};
    for (const auto state : states) {
        value.state = state;
        if (state == ts::ExecutionOperationState::BROKER_ACCEPTED || state == ts::ExecutionOperationState::SETTLED)
            value.broker_trade_id = "offline-" + std::to_string(value.trade_id);
        const auto id = u.next_journal_event_id_for_append();
        if (id.kind != ts::StorageResultKind::APPLIED) throw std::runtime_error(id.message);
        checked(u.append_journal({id.value, "EXECUTION_OPERATION", "operation:" + value.operation_id,
            value.state_revision, 1, ts::ExecutionRecoveryManager::operation_key(value), 1, value}));
        ++value.state_revision;
    }
}

// Independent one-step series avoid measuring quadratic fixture construction.
// Every completion still uses the normal validated storage transition.
void prepare(ts::TradingSystemStorage& s, std::uint64_t count) {
    std::vector<ts::TradeSettlement> history;
    history.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t first = 1; first <= count; first += 256) {
        auto u = s.begin();
        for (std::uint64_t id = first; id <= count && id < first + 256; ++id) {
        if (id == count) checked(u.register_history_consumer("benchmark.v1", "history.v1"));
        const auto key = "benchmark-" + std::to_string(id);
        ts::SeriesCheckpoint before;
        before.series = {id, 7, 0, 0}; before.status = ts::SeriesStatus::WAITING_OUTCOME;
        before.current_group_id = id; before.current_intent_id = id;
        before.used_intents = {id}; before.used_intent_keys = {key};
        checked(u.put_series(before, 0));
        ts::MoneyManagementStateRecord mm{"mm-" + std::to_string(id), "benchmark.fixed.v1", 1, 0, 0, {{"stake_minor", 100}}};
        checked(u.put_money_management(mm, 0));
        ts::ReservationRecord reservation;
        reservation.reservation_id = id; reservation.risk_scope_id = 1000; reservation.intent_id = id;
        reservation.execution_group = {id, 1}; reservation.cardinality = ts::ExecutionCardinality::EXACTLY_ONE;
        reservation.stake = usd(100); reservation.potential_risk = usd(100);
        reservation.account_revision = 1; reservation.idempotency_key = key;
        checked(u.put_reservation(reservation, 0));
        ts::ExecutionRosterRecord roster{id, id, 1, {{id, 11, 1000, usd(100)}},
            {{id, id, 1000, usd(100), usd(100), key}}, 1};
        checked(u.put_roster(roster));
        checked(u.put_physical_trade({id,id,id,11,1000,"ADMITTED",{},0,1}, 0));
        operation(u, {key,key,id,id,id,11,1000,ts::ExecutionOperationState::PREPARED,0,{},1}, true);
        ts::SettlementTransition transition;
        transition.settlement = {{id,id,id,id,ts::OutcomeKind::WIN,ts::ExecutionEvidence::EXECUTED,usd(80)},usd(80),{},true,1};
        const auto event = u.next_journal_event_id_for_append();
        transition.journal = {event.value,"SETTLEMENT_APPLIED","group:" + std::to_string(id),1,1,
            "settlement-" + std::to_string(id),1,ts::detail::settlement_to_json(transition.settlement.settlement)};
        transition.physical_trade = ts::PhysicalTradeRecord{id,id,id,11,1000,"SETTLED","offline-" + std::to_string(id),1,1};
        transition.logical_currency = optionx::CurrencyType::USD;
        checked(u.record_physical_settlement(transition));
        ts::ExecutionGroupAggregator group(id,{id,1},{id},optionx::CurrencyType::USD,2);
        ts::SeriesProgression owner(before.series);
        if (owner.hydrate({before.series,before.status,id,id,0,{}},group,{}, {id},{key}) != ts::ProgressionResult::APPLIED ||
            owner.apply_group_completion({transition.settlement.settlement},0) != ts::ProgressionResult::APPLIED)
            throw std::runtime_error("benchmark owner setup failed");
        const auto snapshot = owner.snapshot();
        auto after = before;
        after.series = snapshot.series; after.status = snapshot.status;
        after.current_intent_id = snapshot.current_intent_id; after.current_group_id = snapshot.current_group_id;
        after.current_step = snapshot.current_step; after.current_outcome = snapshot.outcome;
        after.receipts = {transition.settlement.settlement};
        transition.series = after;
        reservation.state = ts::RiskReservationState::SETTLED; reservation.state_revision = 1;
        transition.reservation = reservation;
        mm.state_revision = 1; mm.last_settlement_id = id;
        transition.money_management = mm;
        checked(u.apply_group_completion_atomic(transition));
        history.push_back(transition.settlement.settlement);
        }
        checked(u.commit());
    }
    // A separate growing, valid checkpoint payload isolates serializer/hydration cost.
    // It is not a claim that the cohort was progressed through one live series.
    auto hot = read(s.series(count));
    const auto revision = hot.series.state_revision++;
    hot.receipts = std::move(history); hot.used_intents.clear(); hot.used_intent_keys.clear();
    for (std::uint64_t id = 1; id <= count; ++id) {
        hot.used_intents.push_back(id); hot.used_intent_keys.push_back("benchmark-" + std::to_string(id));
    }
    auto u = s.begin();
    checked(u.put_series(hot,revision));
    for (std::uint64_t offset : {1U,2U}) {
        const auto id = count + offset;
        operation(u, {"pending-" + std::to_string(id),"client-" + std::to_string(id),
            id,id,id,offset == 1 ? 11U : 12U,offset == 1 ? 1000U : 2000U,
            ts::ExecutionOperationState::PREPARED,0,{},1}, false);
    }
    const auto id = count + 3;
    checked(u.put_physical_trade({id,id,id,11,1000,"SETTLED","fx-pending",0,1},0));
    checked(u.put_settlement({{id,id,id,id,ts::OutcomeKind::WIN,ts::ExecutionEvidence::EXECUTED,
        ts::MoneyAmount{80,2,optionx::CurrencyType::EUR}},{80,2,optionx::CurrencyType::EUR},{},false,1}));
    checked(u.commit());
}

Json footprint(ts::TradingSystemStorage& s, const std::string& table) {
    mdbxc::KeyValueTable<std::string,std::string> rows(s.connection(),table);
    std::vector<std::pair<std::string,std::string>> values; rows.load(values);
    std::uint64_t bytes = 0;
    for (const auto& value : values) bytes += value.second.size();
    return {{"rows",values.size()},{"value_bytes",bytes}};
}

int main(int argc, char** argv) {
    try {
        if (argc != 5) throw std::runtime_error("usage: benchmark <path> <count> <prepare|startup|audit|recover|readiness|risk|series|valuation|outbox|migrate|shadow> <label>");
        // argv[4] is an explicit run label, retained in every result.
        const auto count = std::stoull(argv[2]);
        const std::string mode = argv[3];
        if (count < 1 || count > 100000) throw std::runtime_error("count outside benchmark budget");
        if (mode == "prepare" && std::filesystem::exists(argv[1])) throw std::runtime_error("fixture already exists; choose a fresh path");
        mdbxc::Config config; config.pathname = argv[1]; config.no_subdir = true;
        const auto opened = Clock::now();
        ts::TradingSystemStorage storage(config);
        const auto startup_ms = std::chrono::duration<double,std::milli>(Clock::now()-opened).count();
        std::cout << Json{{"mode","startup"},{"completed",count},{"label",argv[4]},
            {"elapsed_ms",startup_ms},{"memory",memory()},{"admission_verified",storage.admission_scope_index_verified()}}.dump() << std::endl;
        const auto begin = Clock::now();
        Json result = Json::object();
        if (mode == "prepare") prepare(storage,count);
        else if (mode == "startup") return 0;
        else if (mode == "audit") checked(storage.audit_admission_scope_index());
        else if (mode == "migrate") { auto u = storage.begin(); checked(u.rebuild_recovery_index()); checked(u.commit()); }
        else if (mode == "recover") {
            const auto recovered = ts::ExecutionRecoveryManager::recover(storage);
            if (!recovered.succeeded()) throw std::runtime_error(recovered.diagnostic);
            result["operations"] = recovered.operations.size();
        } else if (mode == "readiness") {
            ts::FakeExecutionClock clock(1); ts::ExecutionRecoveryManager manager(clock);
            const auto ready = manager.durable_readiness(storage);
            if (!ready.journal_valid || ready.global_block) throw std::runtime_error(ready.diagnostic);
            result["blocked_scopes"] = ready.blocked_risk_scopes.size();
            result["completion_operation_comparisons"] = count * (count + 2);
        } else if (mode == "risk") {
            const auto records = storage.reservations();
            if (!records.succeeded()) throw std::runtime_error(records.message);
            std::vector<ts::RiskReservation> tokens;
            for (const auto& r : records.values) tokens.push_back(r.to_risk_reservation());
            ts::RiskAdmissionConfig c; c.scope = {ts::RiskScopeKind::ACCOUNT,1000};
            ts::RiskAdmission owner(c);
            const auto hydrated = owner.hydrate({ts::RiskAvailability::SUPPORTED,usd(1000000000),1,1},tokens,count+1);
            if (hydrated.kind != ts::RiskAdmissionKind::APPLIED) throw std::runtime_error("risk hydration failed");
            result["reservations"] = tokens.size();
        } else if (mode == "series") {
            const auto checkpoint = read(storage.series(count));
            ts::SeriesProgression owner(checkpoint.series);
            if (owner.hydrate({checkpoint.series,checkpoint.status,checkpoint.current_intent_id,checkpoint.current_group_id,
                checkpoint.current_step,checkpoint.current_outcome},{},checkpoint.receipts,
                {checkpoint.used_intents.begin(),checkpoint.used_intents.end()},
                {checkpoint.used_intent_keys.begin(),checkpoint.used_intent_keys.end()}) != ts::ProgressionResult::APPLIED)
                throw std::runtime_error("series hydration failed");
            const auto mm = read(storage.money_management("mm-" + std::to_string(count)));
            result["receipts"] = checkpoint.receipts.size(); result["mm_revision"] = mm.state_revision;
        } else if (mode == "valuation") {
            const auto pending = storage.pending_valuations();
            if (!pending.succeeded()) throw std::runtime_error(pending.message);
            result["pending"] = pending.values.size();
        } else if (mode == "outbox") {
            const auto page = storage.pending_notifications("history.v1",64);
            if (!page.succeeded()) throw std::runtime_error(page.message);
            result["envelopes"] = page.values.size();
        } else if (mode == "shadow") {
            ts::RecoveryDiscoveryQuery query; query.account_id = 11; query.risk_scope_id = 1000;
            const auto page = storage.recovery_discovery(query);
            if (!page.succeeded()) throw std::runtime_error(page.message);
            result = {{"items",page.entries.size()},{"index_visits",page.index_visits},{"index_point_reads",page.index_point_reads},
                {"canonical_reads",page.canonical_reads},{"metadata_reads",page.metadata_reads},{"value_bytes_read",page.payload_bytes_read}};
        } else throw std::runtime_error("unknown benchmark mode");
        result["elapsed_ms"] = std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        result["mode"] = mode; result["completed"] = count; result["label"] = argv[4]; result["memory"] = memory();
        // Untimed inventory. These are serialized value bytes, not physical disk I/O.
        for (const char* table : {"ts_journal","ts_reservations","ts_settlements","ts_series","ts_mm_state"})
            result["inventory"][table] = footprint(storage,table);
        std::cout << result.dump() << std::endl;
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 1; }
}
