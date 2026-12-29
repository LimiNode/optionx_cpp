# Manual SimulatorPlatform (SIM-4B)

A finite, credential-free DEMO account behind the ordinary OptionX
`BaseTradingPlatform` and `BaseTradingApi` interfaces. Include
`<optionx_cpp/platforms/SimulatorPlatform.hpp>` (also available from
`<optionx_cpp/platforms.hpp>`). The [core](simulator-core.md) remains the
only owner of money, events and outcomes. This facade is neither a live broker
nor an automatically persisted ledger.

## Run The Example

[simulator_platform_example.cpp](../examples/simulator_platform_example.cpp)
is a standalone C++17 consumer. Its in-memory provider goes through the real
Router. No credentials, sleep, sockets or broker configuration are required.

```sh
cmake -S . -B .build/sim4b -DOPTIONX_BUILD_DEPS=ON -DOPTIONX_BUILD_TESTS=ON -DOPTIONX_BUILD_SIMULATOR_EXAMPLES=ON
cmake --build .build/sim4b --config Debug --target simulator_platform_example simulator_platform_test
```

Run the binaries in the build directory (under `Debug` for Visual Studio).
The example prints trade 101 at OPEN_SUCCESS and WIN with the **same**
`option_hash`. A 10 USD stake at 80% yields 8 USD net and a balance of 108.

## Account And Ownership

1. On one owner thread, register a provider with `MarketDataRouter`. Keep both
   alive through unsubscribe and Router shutdown; dispatch provider callbacks
   on that owner. The platform does not drive the host's provider loop.
2. Set `platforms::simulator::Config`: immutable instance, positive internal
   account ID, non-reused run ID, core account label, native currency/scale,
   initial balance, policy, execution limits and explicit source mappings.
   Call `configure(std::move(config))` once. Invalid configuration returns
   false. `configure_auth` always returns false.
3. Call `bind_market_data(router, provider, source_index)` for each configured
   source, then `run(false)`. Check `is_connected()`; `run(true)` is
   unsupported. A connected account does not imply a READY subscription or
   a fresh quote. A run with no sources cannot open a trade. `connect` reports
   local readiness synchronously; `disconnect` requests shutdown.
4. Set callback slots on the owner, outside dispatch. Keep targets alive until
   explicit shutdown. Use `place_trade`, `fetch_trade_result` and
   `fetch_trade_history` to queue commands from producers. Only the owner
   advances time, changes bindings or consumes `account_snapshot()` and
   diagnostics. Stop producers before destroying the owner.

`get_info<T>` and account events read immutable snapshots, not a second
ledger. Use the configured DEMO/account/currency scope. For payout and limits
supply symbol, side and duration via `AccountInfoRequest`; a nonzero timestamp
must be the current owner second. Policy availability does not reserve funds
or guarantee a quote. Missing numeric facts return NaN (floating point) or
-1 (integer); missing enum facts return UNKNOWN. Check availability before
using them. Balance is the current ledger balance, not spendable funds.
`account_snapshot()` distinguishes reserved, exposed and available minor units.

## One Owner Pass

Time starts at 0 ms. `process()` runs a pass at the current time;
`advance_to(T)` rejects backward time, recursion and invalid lifecycle states.
No sleep or periodic task determines an economic price or deadline.

1. Freeze the pending Router observations and TaskManager command batch.
2. Drain core events **before T** at their own times, including notifications.
3. At T apply the frozen READY/status and tick observations in FIFO order.
   Owner receipt at T is distinct from the provider timestamp.
4. Execute the frozen commands at T. Then drain core events due at T in
   existing (time, sequence) order, including opening and final delivery.
   Work posted by callbacks, even during step 2, waits for another pass.

Between passes, drain pending observations before calling
`unbind_market_data(index)`. Detach fences that generation. Rebinding starts a
new one; it cannot provide expiry evidence for an older opening. See the
[as-of and READY rules](simulator-market-data-multisource.md). A quote stamped
at expiry but received after the configured wait deadline is too late.

## Orders And Readback

Use a distinct nonzero physical `TradeId` per request, including requests from
the same signal. For durable history reserve it before sending. A zero ID
requests the instance's `on_trade_id()` allocator on the owner; a missing,
throwing, zero or duplicate allocation fails before opening. Preserve the full
[instance/account/run/command tuple](simulator-api-contract.md) in
`option_hash`; `option_id` can repeat across runs.

| Observation | Meaning |
| --- | --- |
| `place_trade` false | Not admitted (including duplicate explicit ID, stopped, null or exhausted budget); no callback or money movement |
| true | Queued only. No promise of allocation, reservation or opening |
| CANCELED_TRADE | Accepted but canceled before opening; no exposure |
| OPEN_ERROR | Invalid DTO, failed allocation, eligibility, funds, quote or headroom check; no open position |
| OPEN_SUCCESS | Opened once, stake exposed; even a coarse step reports this stage |
| WIN / LOSS / STANDOFF | Confirmed final net result once, after any response delay |
| CHECK_ERROR + IN_PROGRESS | Opened but UNRESOLVED; exposure remains. No retry, synthetic loss, refund or later repricing |

Each stage goes to the request listeners and instance result slot with owned
copies. Simulator listener exceptions are counted by `callback_errors()` and
do not suppress other listeners. The existing generic `post_task` contract
still applies to host-supplied tasks and their cancellation handlers: keep
those nonthrowing.

Result queries require the full hash (query or seed). Contradictory seed
IDs, platform, account type or currency reject admission. An admitted lookup
of an unknown/foreign identity returns CHECK_ERROR / INVALID_REQUEST, not
another trade. WAITING_CLOSE reveals no terminal profit or price, though
account balance may already reflect settlement. History returns only
delivered financial outcomes in command order; AUTO selects the first
positive place, send, open or close date. A requested export comment fills
empty comments only. No broker retry loop.
Accepted reads canceled at shutdown complete once with CLIENT_FORCED_CLOSE
or an unsuccessful history result.

## Limits And Shutdown

- DEMO, one native currency, SPRINT BUY/SELL and positive integer duration
  in seconds. Exact-grid stakes only (0..8 decimals); no FX or rounding to
  fit the stake. Initial balance plus outstanding win headroom must fit
  2^52-1 minor units, preserving round trips through the public double DTO.
- `execution.max_records` (1..1,000,000) bounds lifetime admitted requests,
  including invalid or canceled ones. The book supports 64 lifetime bindings
  and 4096 events. Over 4096 queued observations in a pass blocks the book;
  do not rely on partial input or rolling eviction. Bound host query traffic
  and use a new scenario instead of retaining history indefinitely.
- Call `shutdown()` on the owner before destroying callbacks. A callback can
  request stop; the outer pass finishes shutdown without recursion. A stop
  request from a producer closes admission immediately; the owner must still
  pump or call shutdown to finish. Bindings are fenced, pending commands
  canceled, then the core flushes undelivered results and classifies opened
  but unsettled trades as unresolved. Repeated shutdown is harmless.
- Destruction alone suppresses simulator callbacks. This platform is one-shot:
  create a new instance and a new run ID after shutdown. Export history and
  preserve unresolved risk explicitly. There is no automatic replay or recovery
  of the simulator ledger. The [offline integration test](simulator-history.md)
  demonstrates explicit history export and risk readback.
