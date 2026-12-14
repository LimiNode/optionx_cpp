# Simulator SIM-4A: Public API Boundary

Status: Draft contract and executable DTO prototype. The public
`SimulatorPlatform` runtime is **not implemented** by this PR. Independent
review of this boundary precedes that implementation. The supported opt-in
include is `<optionx_cpp/simulator_api.hpp>`; the existing pure
`simulator.hpp` remains free of public DTO/Router/storage dependencies.

## Existing API Audit

Paths below are relative to `include/optionx_cpp/`.

| Existing contract | Reuse and implementation constraint |
| --- | --- |
| `platforms/common/BaseTradingPlatform.hpp` | Reuse lifecycle, EventBus, TaskManager, account/condition handlers and `post_task`. Its virtual `configure(unique_ptr<IEndpointConfig>)` casts to `IAuthData`; a simulator-specific override accepts only its value config, without fake credentials or changes to broker auth. |
| `platforms/common/BaseTradingApi.hpp` | Reuse `place_trade`, `fetch_trade_result`, history and existing callback signatures. `true` means local admission, not opening. Override callback/ID-provider accessors with **instance-owned** slots: base fallbacks are function-static. |
| `data/IEndpointConfig.hpp`, `data/account/IAuthData.hpp` | Future `SimulatorPlatformConfig` derives from `IEndpointConfig`, not `IAuthData`. Reject unrelated config; never send an AuthDataEvent for a virtual account. |
| `utils/tasks/TaskManager.hpp` | Transport external commands to one owner; its wall-clock periodic tasks are not the simulation clock. No second scheduler/event bus. |
| `data/trading.hpp` | Reuse signed `int64_t` account ID, `uint32_t` local trade ID, TradeRequest/TradeResult/TradeResultQuery and existing states. Do not change serialized types. |
| `data/account/BaseAccountInfoData.hpp` | Implement a read model over core snapshots, not another balance owner. Use existing AccountInfoRequest availability conventions; unsupported data must not fabricate a valid zero. |
| `data/account/TradingConditionUpdate.hpp` | Publish existing condition updates resolved from the immutable policy at owner time. Payout is net profit/stake, not stake-plus-profit. |
| `market_data.hpp`, `simulator_market_data.hpp` | Router retains provider/subscription ownership; reuse SimulatorMarketDataBinding and QuoteBook's owned ingress, provenance and generation checks. Do not expose mutable provider internals. |
| `platforms/SimulatorPlatform/SimulatorCore.hpp` | Sole integer ledger and economic scheduler. Current final callback alone cannot deliver every intermediate opening transition in a coarse advance; see the runtime gate below. |

No implementation or retry changes to IntradeBar, BaseTradingApi,
BaseTradingPlatform or their existing callback contracts are included here.
`ExecutionRecovery` UNKNOWN states belong to Trading System, not `TradeState`.

Proposed runtime declarations (design only, not supplied by this prototype):

```cpp
struct SimulatorPlatformConfig final : IEndpointConfig {
    SimulatorIdentityScope identity;
    SimulatorAccountConfig account;
    SimulatorExecutionConfig execution;
    // Validated policy and external Router binding keys, not provider credentials.
};
class SimulatorPlatform final : public BaseTradingPlatform, public BaseTradingApi {
public:
    bool configure(std::unique_ptr<IEndpointConfig>) override;
    bool place_trade(std::unique_ptr<TradeRequest>) override;
    trade_result_callback_t& on_trade_result() override;
    trade_id_provider_t& on_trade_id() override;
    // Existing result/history/account roles and lifecycle remain the public surface.
    bool advance_to(std::int64_t owner_time_ms); // manual mode, owner thread only
};
```

Constructor/read-model wiring, result/history overrides and the owner checkpoint
hook are implementation work, not an already usable declaration set.

## Versioned Identity

The host supplies a persistent simulator instance ID, positive internal account
ID and non-reused run ID. The core's string account label is bound separately
to that account for the mapper lifetime. Account identity is not a container
index; one account may have many runs. The host must persist allocations if
references survive restart. This prototype does not implement a global allocator,
account registry, resumable core or durable command/request mapping.

The authoritative virtual identity is a tuple encoded as:

```text
optionx.sim/v1:<instance-byte-count>:<instance>:<account>:<run-byte-count>:<run>:<command>
```

Instance/run components are 1..128 printable ASCII bytes; the core account label
is 1..64 bytes. Length prefixes prevent ambiguity when components contain
delimiters. Command is positive and fits `int64_t`. `TradeResult::option_id`
is the checked command number, **unique only within this scope**; no hashing,
truncation or claim of globally unique numeric IDs. `option_hash` carries the
full tuple. The existing core ID `sim/<label>/<command>` remains scenario-local
and unchanged. It becomes a public broker-side identity only after reservation.

SIM result lookup requires the full `option_hash`. If supplied, numeric ID and
local trade ID must agree. Numeric-only lookup cannot distinguish runs and is
rejected for SIM only; existing broker query contracts are unchanged. A future
facade must retain an owned original TradeRequest binding per accepted command
and enforce unique local trade IDs. The mapper checks native account/order
compatibility but **does not authenticate snapshot provenance or replace that
binding**: passing another core's identical snapshot to the wrong mapper is a
host ownership error, not a detectable global ID collision.

Changing identity/account/scale while commands exist is forbidden. Starting a
new scenario after shutdown requires a new run ID, even if the core's local
command counter restarts at 1. No reconnect may silently rebind old history.

## Money And DTO Prototype

`SimulatorDtoMapper` owns immutable copies of scope and account configuration.
It has no task loop, callback storage, persistence, mutable ledger or broker
access. It accepts a deliberately narrow first profile:

- Explicit nonzero local trade ID, configured account, DEMO/native currency.
- BUY/SELL enum semantics, SPRINT duration in seconds, nonempty symbol.
- Positive stake exactly on the configured 0..8 decimal native money grid.
- No absolute expiry, refund or min-payout override in this prototype;
  unsupported values fail rather than being ignored.

The input rule is version 1 exact-grid normalization: locale-independent
`to_chars(fixed, decimals)`, checked integer digits, then equality of the
decimal projection to the original input double. No implicit rounding of a
sub-minor-unit stake. Nonfinite, overflow and unrepresentable values fail.
Magnitude is limited to 2^53-1 minor units **and** must survive decimal
round-trip; this is a DTO projection limit, not a new core ledger limit.
Policy availability, stake limits, duration eligibility and funds checks still
belong to SimulatorCore after queue acceptance.

An empty prototype mapping result is an explicit unsupported/unrepresentable
boundary result, not a financial outcome. The future facade must validate its
DTO-representable money envelope before accepting work and define one error
completion for mapping failures; silently dropping an accepted callback is not
an allowed runtime policy. The mapper itself never delivers callbacks.

Outgoing integer money is projected once to public double, with checked
representability. The round-trip is a representability test, never a ledger
update. Repeated projections/queries cannot settle or credit anything. Core
balances, reservations, exposure and P&L remain integer-native. Cross-currency
conversion and FX are not part of this adapter. Prices use each tick's explicit
scale; no instrument precision is guessed.

The mapper leaves all balance presence flags unset. The caller may attach a
checked **latest** `balance(core.account())` via `TradeResult::set_balance`.
Historical open/close balance snapshots are not provided by the core and are
not fabricated. Latest account balance may already reflect economic settlement
while that trade's delayed public result remains WAITING_CLOSE.

## Lifecycle Mapping

| Core fact | Public projection |
| --- | --- |
| QUEUED / PENDING | WAITING_OPEN; queue acceptance does not prove reservation/opening |
| OPEN | OPEN_SUCCESS, live_state IN_PROGRESS; frozen payout/open quote |
| FAILED_OPEN | OPEN_ERROR with existing core error code; reservation already released |
| SETTLED, no delivered core notification | WAITING_CLOSE, live_state IN_PROGRESS; no terminal price/P&L |
| SETTLED, notification delivered | WIN / LOSS / STANDOFF with native net P&L |
| UNRESOLVED, no delivered notification | WAITING_CLOSE, live_state IN_PROGRESS |
| UNRESOLVED, notification delivered | CHECK_ERROR, live_state IN_PROGRESS; retained opened exposure |
| CANCELED before opening | CANCELED_TRADE; release reserved funds only, never opened exposure |

`callback_ms` is the core's actual delivery marker, not a guessed
`expiry + response_delay`. Result queries use the same projection and cannot
bypass delay. Shutdown explicitly flushes pending core notifications and may
therefore make a result visible before its normal delayed time. Destruction
does not invoke callbacks; explicit shutdown is required. After opening,
shutdown creates UNRESOLVED/SHUTDOWN, not loss, refund or failed opening.
Missing/stale/incompatible expiry quotes never become synthetic financial loss.

`place_date`/`send_date` use core receipt time; open date is actual open time;
close date is the frozen economic expiry, not delayed callback time or later
quote-receive deadline. Projection is of a current owned snapshot at current
owner time, not an API for reconstructing arbitrary past snapshots.

## Owner Clock And Runtime Gate

Proposed future facade: one instance per configured virtual account; manual
clock is the first acceptance target. `run(false)` + `process()` must not sleep
to drive economic time. A distinct reviewed real-time mode can derive owner
time from a monotonic anchor while preserving that same ordering.

At an owner checkpoint T, first drain bounded ingress records already accepted
for T in their stable enqueue order (tick/status/detach/rebind remain ordered
observations), then external platform commands at T, then core due events and
their callbacks. A callback-enqueued command executes on the next owner pass,
not recursively. Core events have their existing `(time, sequence)`
order. Quotes received after a deadline cannot revise an earlier decision;
coarse and fine advancement must retain SIM-3C historical generation rules.

For `advance_to(T)` with existing earlier economic events, drain/advance each
earlier event checkpoint **before** stamping newly arrived ingress or commands
at T. TaskManager must not process a future command at the previous core time.
Ingress callbacks enqueue small owned records, not direct core calls. A manual
facade needs an explicit owner checkpoint hook integrated with existing tasks;
base periodic wall-clock processing alone does not establish this contract.

The current core exposes final NOTIFY callbacks but no phase observation hook.
Polling once after a coarse advance can lose OPEN_SUCCESS. A subsequent PR
must add a narrowly reviewed observation boundary or equivalent integration
that captures opening and terminal events exactly once, without replacing the
economic scheduler. This PR does not claim that gap is solved.

Future facade callbacks and ID-provider slots are per-instance and owner-loop
confined. Public cross-thread commands use existing post_task acceptance and
shutdown-cancel semantics. A rejected task has no callback/financial effect;
an accepted task canceled before execution produces one pre-open cancellation.
Owned request snapshots and callback targets survive until drain. User callback
exceptions follow the existing core error counter; no callback is invoked under
a storage transaction. No raw-this callback may outlive its owner.

Shutdown first closes command admission, retires Router binding generations,
drains/cancels owner work, explicitly shuts down core, delivers remaining
notifications and only then releases handlers/providers. Repeated shutdown is
idempotent; an opened unresolved trade remains exposure in the final snapshot.
Persistence/restart of the simulator ledger is a separate gate, not implied by
the versioned identity encoding.

QuoteBook and core have finite **lifetime** observation/command budgets, not
rolling retention. Budget exhaustion fails closed; this is not unlimited paper
trading. Before long-running mode, a separate retention design must retain all
pending/open/unresolved expiry/deadline windows, source epochs and replay/dedup
evidence. No eviction is implemented here.

## Executable Slice And Next Acceptance

`simulator_api_contract_test` exercises tuple isolation, delimiter ambiguity,
numeric bounds, native normalization, queue/reserve/open separation, all three
outcomes, delayed visibility, unresolved exposure, shutdown and lookup binding.
`simulator_api_consumer_test` compiles the supported aggregate in strict C++17.
`simulator_api_contract_example` composes the existing fixture/core with an
ordinary TradeRequest, its existing cloned callbacks, TradeResultQuery and a
read-only account snapshot; it makes no network calls and needs no credentials.

```powershell
cmake -S . -B .build/sim4a -DOPTIONX_BUILD_DEPS=ON `
  -DOPTIONX_BUILD_TESTS=ON -DOPTIONX_BUILD_SIMULATOR_EXAMPLES=ON
cmake --build .build/sim4a --config Debug --target simulator_api_contract_test `
  simulator_api_consumer_test simulator_api_contract_example
```

The example is intentionally **not** a BaseTradingApi facade. After independent
review, the next runtime PR must demonstrate the same request/result/account
scenario through BaseTradingPlatform + BaseTradingApi, credential-free config,
Router binding, manual owner ordering, opening callbacks under coarse advance,
per-instance callback isolation, task rejection/cancel and staged shutdown.
No full facade, generic scheduler, ledger persistence, TradeRecordDB projection
or Trading System integration is authorized by this prototype.
