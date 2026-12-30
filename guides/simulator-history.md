# Offline Signal And History Acceptance

[simulator_history_test.cpp](../tests/simulator/simulator_history_test.cpp)
is the complete C++17 harness. It uses public OptionX aggregates, the
[manual platform](simulator-platform.md), a fixture provider dispatched
through the Router and fresh synthetic MDBX directories. No broker config,
live endpoint, MegaConnector or user's database is involved.

```sh
cmake -S . -B .build/sim-history -DOPTIONX_BUILD_DEPS=ON -DOPTIONX_BUILD_TESTS=ON
cmake --build .build/sim-history --config Debug --target simulator_history_test
```

Run `simulator_history_test` in the build directory (under `Debug` on MSVC;
include the build's `bin` on PATH on Windows). Each case creates and removes
its own directory under the working directory. Do not supply an existing DB.

## One Signal, Two Expiries

1. A persisted `TradeSignal` supplies the common signal ID and two physical
   requests. `RiskAdmission` reserves 20 USD for the full split group.
   `TradeRecordDB::assign_trade_id` reserves two IDs above 32 bits **before**
   submission. The signal stores both and the group fixes its roster.
2. Both 10 USD BUY contracts open 25 ms after placement at 10.00. At one
   second the price is 10.01 (WIN at 80%, +8 USD). At two seconds it is
   10.00 (STANDOFF, 0). The simulator balance goes from 100 to 108.
   The logical reservation remains until both members settle.
3. `ExecutionGroupAggregator` rejects a contradictory late settlement and
   ignores an exact replay. The group has one positive outcome; the history
   still has **two physical trades**. `RiskAdmission::settle` releases risk once.
4. Explicitly export owned callback snapshots with `TradeRecord::from_trade`
   and `upsert_batch`. Write the signal summary separately. A sparse history
   replay without local IDs uses `reconcile_history` with scoped full SIM
   hashes; stale opening evidence cannot overwrite terminal results.
5. Destroy and reopen both stores. Assert the original binary snapshots,
   allocator position, forward and reverse signal bindings and report.

For MGC-compatible selection, use the same `TradeRecordSelection` for the
list and statistics, with a half-open **OPEN_DATE** UTC millisecond interval,
DEMO, account ID, platform, native currency and signal ID/name. The 1 ms
window here deliberately excludes placement. REAL, EUR and another signal
return no rows. The expected physical report is:

| Net USD | Mean USD | WIN | LOSS | STANDOFF | Overall | Decisive | Profit factor |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 4 | 1 | 0 | 1 | 50% | 100% | +infinity |

Overall uses W/(W+L+S); decisive uses W/(W+L). A draw is neither a loss nor
a refund. Preserve the infinity case explicitly when exporting to formats
without non-finite numbers. Never sum different currencies without valuation.

## Opened Trade Without A Result

The second case commits a submitted reservation in `TradingSystemStorage`.
A confirmed opening lacks expiry evidence. Even a late tick leaves CHECK_ERROR
and IN_PROGRESS, with 1.235 USD exposed. Persist the original trade ID,
full virtual identity and RECONCILIATION_REQUIRED, not a financial result.
After reopening the journal, hydrate the risk owner from that reservation
and the known account snapshot. The same intent is a duplicate, not permission
to submit; a new request exceeds the retained risk limit. No retry is sent.

This test demonstrates a bounded local handoff. Separate history environments
do **not** make signal and trade writes atomic together. It neither restarts
the simulator ledger nor implements a durable projection, a new runtime or
shadow recovery. See [remaining alpha gates](offline-alpha-readiness.md).
