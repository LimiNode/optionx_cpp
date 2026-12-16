# Public API usability audit

Baseline: `84b8b2de`. [SIM-4A](https://github.com/LimiNode/optionx_cpp/pull/212)
is an existing contract prototype, **not** a second platform or part of that
baseline. This is a point-in-time audit and change plan; see the individual
implementation PRs for the supported surface at their revisions.
[Trade storage evidence and migration](trade-record-db-audit.md).

## Start with the task

Paths below are relative to `include/optionx_cpp/`. Prefer the narrowest
supported aggregate. A reachable implementation class is not by itself a
supported standalone include. See [header policy](api-and-header-contracts.md).

| User task | Baseline C++17 consumer path and cost | Decision / acceptance |
|---|---|---|
| Open a simulated trade | [Core example](../examples/simulator_core_example.cpp): build policy, validate snapshot, create account, execution options and quote fixture, enqueue a core order, advance, query. The [SIM-4A example](https://github.com/LimiNode/optionx_cpp/blob/d3e6347cd96e804553879ae7793e68cb66e26bab/examples/simulator_api_contract_example.cpp) additionally maps a `TradeRequest`, projects result and dispatches callbacks. | A single named `simulator::Config`, checked compilation and ordinary `TradeRequest`. Keep the example offline. Do **not** pretend `SimulatorPlatform` runs before SIM-4B. |
| Connect a feed | [Router](../examples/market_data_router_example.cpp): register a `BaseMarketDataProvider` and retain a returned subscription handle. [Simulator binding](simulator-market-data.md) currently handles generations. | The host selects sources. Internal binding owns generation, epoch and READY; request acceptance is not stream readiness. |
| Get a balance | `BaseTradingPlatform::get_info<T>` is a typed query with provider-specific availability; the core exposes `account().balance_minor`, SIM-4A checks representability in `mapper.balance`. | One account read. Preserve native currency, precision and missing/invalid distinction. Never use a default zero as proof of availability. |
| One week of history | [DB example](../examples/trade_record_db_example.cpp): set `HALF_OPEN`, UTC bounds, use `find_records` and check `ok()` before `records`. | Share selection, not pagination, between list and statistics. Explicitly distinguish canonical timestamp from open and close. |
| Win rate by symbol | Same example: select USD, materialize snapshots, call `TradeStatsCalculator::calc` and inspect `by_symbol`. | `db.get_stats(query)` with independent symbols; no FX prerequisite for counting and no seconds array unless requested. |
| Custom source and graceful stop | [Lifecycle example](../examples/lifecycle_stack_example.cpp) implements a provider and owner executor. Register dependencies first, start explicitly, call `process()`; after `shutdown()` continue to `is_stopped()`. | No implicit thread, scheduler or destruction ordering. Retry failed unsubscriptions while the provider still lives. |
| Distinguish errors | Empty `find_records` succeeds with no rows. `find_records_vector` cannot distinguish it from a closed DB. `enqueue_*` returning success does not imply completion. | Preserve status-bearing direct methods, callback delivery on `process/flush/shutdown`, and separate admission failure. |
| Two platforms | `BaseTradingApi::on_trade_result` and `on_trade_id` return mutable function-static slots. Two non-overriding endpoints can replace each other's callbacks. `IntradeBarPlatform` overrides both. | Make defaults instance-owned. Assign distinct ID providers, invoke both, destroy one and repeat. No new cross-thread mutation guarantee. |

## Inventory and boundaries

| Level | Entry point | Ownership, operations and constraints |
|---|---|---|
| User | `platforms.hpp`: `platforms/{common/BaseTradingPlatform,IntradeBarPlatform}.hpp` | `BaseTradingPlatform` already inherits `BaseTradingApi`. One endpoint contract: `configure(unique_ptr<IEndpointConfig>)`, `run`, connect/disconnect, `place_trade(unique_ptr<TradeRequest>)`, `fetch_trade_result`, `fetch_trade_history`, `shutdown`. Configuration acceptance, authentication callback and settlement are three events. `post_task` confines HTTP state to its owner. No change to broker interpretation, retries or login. |
| User | `data.hpp` / `data/trading.hpp` | `TradeSignal`, `TradeRequest`, `TradeResult`, `TradeResultQuery`, `TradeHistoryRequest/Result`, `TradeRecord`, `SignalRecord`, `TradeState`, `TradeErrorCode`. Owners transfer requests/results or receive snapshots; use typed broker evidence, not a local status cast. Use `AccountInfoRequest` and `AccountInfoUpdate` for account data. |
| User / extension | `market_data.hpp` | `MarketDataRouter`, `register_provider`, `subscribe_ticks/bars[_weak]`, continuity, `process` and shutdown. Weak recipients are distinct from source ownership. Keep an executor running through physical unsubscribe. [Router contracts](market-data-router.md). |
| User | `storages.hpp` | `storage::TradeRecordDB`, `SignalRecordDB`, `ServiceSessionDB`. Both history services have immediate `upsert/write/find_*` and queued methods, explicit IDs and independent MDBX connections. Signal `find_by_uid` returns a list, trade `find_by_uid` one snapshot. Do not promise a shared commit. |
| Advanced | `simulator_policy.hpp`, `simulator.hpp`, `simulator_market_data.hpp` | `SimulatorPolicySnapshot`, `SimulatorCore`, fixture, source selection and routing. No dependency on platform HTTP or MDBX for a fixture. One manual monotonic UTC ms clock; no look-ahead; unresolved exposure remains reserved. |
| Advanced | `trading_system.hpp` | `TradeIntent`, `TradeSeries`, `ExecutionGroupAggregator`, `SeriesProgression`, `RiskAdmission`, durable storage and recovery. No second trade lifecycle. This is a component aggregate including MDBX, not a complete `TradingSystem` runtime facade. |
| Advanced | `lifecycle.hpp`, `components.hpp`, `utils.hpp` | `ILifecycleModule` and `LifecycleStack` are non-owning. `run(false)` means caller-driven; do not drive a worker platform twice. `BaseComponent`, `EventBus` and `TaskManager` are extension facilities. [Lifecycle](lifecycle-stack.md). |
| Advanced | `storages.hpp` | Standalone `TradeStatsCalculator`, `TradeMetaStatsCalculator`, time zones, selection and balance/equity policies remain usable on vectors, without opening a DB. |
| Internal | Family leaves and `detail` | Compiled policy, mapper/command receipts, generation and queue state, MDBX tables and projection receipts. Preserve owning aggregate order. `ApiResult` is broker/HTTP evidence, not a generic offline configuration result. |
| Compatibility | `configure_auth`, `intrade_bar::AuthData`, `assign_trade_uid/get_trade_uid`, vector helpers, sort hints | Preserve useful names and explicit migration notes. `TradeUpPlatform` is retired and unsupported. `optionx.hpp` and `bridges.hpp` remain broad opt-ins, not prerequisites for a fixture. |

## Design checks

- [Qt API design](https://wiki.qt.io/API_Design_Principles) and
  [Blanchette, The Little Manual of API Design](https://www.cs.vu.nl/~jbe248/api-design.pdf):
  common cases first, avoid false consistency. Use configuration for both platforms,
  not artificial credentials or a fake auth event for an offline account.
- [C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines)
  I.4 and R.30: name units and express actual ownership. A moved request is
  different from a borrowed lifecycle module. Do not retain borrowed callbacks
  past shutdown.
- [Bloch, Bumper-Sticker API Design](https://www.infoq.com/articles/API-Design-Joshua-Bloch/):
  write consumer calls before committing the interface. Eliminate positional
  runs of numbers and booleans. Performance should not dictate public MDBX keys.
- [Stylos and Myers, The Implications of Method Placement](https://www.cs.cmu.edu/~NatProg/papers/FSE2008-p105-stylos.pdf):
  put the history action on the object users already have, `db.get_stats`.
  Keep a standalone calculator for callers who already have a vector.
- [Arrow status/results](https://arrow.apache.org/docs/cpp/api/support.html) and
  [Asio operations](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/async.html):
  a successful empty value is not a failure; returning from initiation is not
  completion. Reuse OptionX result types. No dependency on these libraries.

## Change sequence and review gates

1. **Correctness**: `storages/TradeRecordDB{.hpp,/TradeRecordDB.ipp}`,
   matcher, fixer, calculators, `data/trading/TradeStats.hpp`. Run the nine
   storage cases first, then compare fixed reads against the same fixture.
   Do not silently rewrite old storage.
2. **ARCH-1**: `data/IEndpointConfig.hpp` remains the root; introduce
   `IPlatformConfig`. Adapt `data/account/IAuthData.hpp` and platform
   `Config` names; keep credential callbacks on the auth role. Test independent
   callbacks and rejected configs through the existing platform aggregate.
3. **SIM-R1**, consuming #212: `data/simulator.hpp` for DTOs,
   `platforms/SimulatorPlatform/` for `platforms::simulator` implementation.
   Separate policy, compiled representation, fixture, core and adapter. Reserve
   `platforms/SimulatorPlatform.hpp` for the future facade. Test public aggregates
   in isolation, multi-source epochs and existing behavior. Do not map LAST to
   REFERENCE by enum ordinal.
4. **SIM-R2**: named fields, `payout = 0.75` means 75% net profit; validate
   finite supported ratios and quantize once to ppm. Keep integer minor money,
   seconds for duration and milliseconds for delays. No public chrono or builder.
   Exercise representable boundaries and deterministic replay in the examples.
5. **DB-R1**: migrate `TradeId` through DTOs, signal links, callback
   providers, serialization and metadata. Fail on low-word collisions; no
   automatic conversion of user histories. Reopen legacy and migrated fixtures.
6. **DB-R2**: `TradeRecordSelection`, flat `TradeRecordFilter` pairs and
   list-only pagination; batch upsert in one transaction. Verify rollback and
   exclude precedence, including zero and negative amount bounds.
7. **DB-R3**: `TradeStatsQuery` and `get_stats`. Compare with standalone
   calculators on DST transitions, concurrent closes, streaks and portfolio
   conversion. Repeat Release measurements. Group axes are independent.

Example target shape (design, not executable at the baseline):

```cpp
auto cfg = std::make_unique<optionx::platforms::simulator::Config>();
cfg->account.currency = optionx::CurrencyType::USD;
cfg->policy.defaults.payout = 0.75;
cfg->execution.open_delay_ms = 150;
// Set required symbols, bounds, account and feed explicitly.
// Later: platform.configure(std::move(cfg));  // not a SIM-4B implementation
```

Keep the storage chain separate from platform refactoring. Check the combined
headers and high IDs in the SIM-4A mapper before recommending integration.
SIM-4B, new functional batches, projection, live/demo traffic, MegaConnector
changes and automatic merges are outside these gates.
