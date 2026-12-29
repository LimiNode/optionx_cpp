# API refactor: integration report

Comparison with [main at 84b8b2de](https://github.com/LimiNode/optionx_cpp/tree/84b8b2de31de540b6dc7b6d926505882c743ab13).
These are separate draft changes, not a release. No changes were made to
user databases, broker retry/authentication behavior, MegaConnector or
the #210 projection. No live or demo orders. The later
[SIM-4B facade](simulator-platform.md) was not part of this measurement.

## Review order and original measurements

The revision table, local test counts and timings below document the
original December 16 run, before the December 20 corrections. They are
not new measurements of the corrected heads. For the new Git trees,
exact-head checks and combined verification see [the DB-R3 review](https://github.com/LimiNode/optionx_cpp/pull/220).

The audit is independent. Review the simulator from existing
[SIM-4A #212](https://github.com/LimiNode/optionx_cpp/pull/212) through ARCH-1, SIM-R1 and SIM-R2;
review corrections, DB-R1, DB-R2 and DB-R3 in that order. The stacks
do not depend on each other. Review each diff against its own base.
After a parent squash, update the child base and verify its diff and new
CI runs again; checks below cover only the listed revisions.

| Draft | Base | Checked revision | Hosted checks |
| --- | --- | --- | --- |
| [#213](https://github.com/LimiNode/optionx_cpp/pull/213) Audit | main | [`0a646414`](https://github.com/LimiNode/optionx_cpp/commit/0a64641441ecbed30e5725401607b03299f137f2) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49816209577), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49816210005) |
| [#214](https://github.com/LimiNode/optionx_cpp/pull/214) Corrections | main | [`176116df`](https://github.com/LimiNode/optionx_cpp/commit/176116df5b3ccbcaa35b214b95bd6aa79104cd32) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49801782968), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49801782729) |
| [#215](https://github.com/LimiNode/optionx_cpp/pull/215) ARCH-1 | [#212](https://github.com/LimiNode/optionx_cpp/pull/212) | [`f437b78f`](https://github.com/LimiNode/optionx_cpp/commit/f437b78f33058f1a58b3905c1c68838a9549b2e2) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49802060221), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49802060262) |
| [#216](https://github.com/LimiNode/optionx_cpp/pull/216) SIM-R1 | [#215](https://github.com/LimiNode/optionx_cpp/pull/215) | [`355aaa3e`](https://github.com/LimiNode/optionx_cpp/commit/355aaa3ecb61e5e829c9b24c9d08388cd86cc502) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49803948639), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49803948719) |
| [#217](https://github.com/LimiNode/optionx_cpp/pull/217) SIM-R2 | [#216](https://github.com/LimiNode/optionx_cpp/pull/216) | [`4f816ac0`](https://github.com/LimiNode/optionx_cpp/commit/4f816ac081c380d5a2cf37cfa44fd36b73a50f23) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49806163467), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49806164128) |
| [#218](https://github.com/LimiNode/optionx_cpp/pull/218) DB-R1 | [#214](https://github.com/LimiNode/optionx_cpp/pull/214) | [`3737042a`](https://github.com/LimiNode/optionx_cpp/commit/3737042a4f602de645c8867441a981bc195ff1a5) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49812166429), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49812166446) |
| [#219](https://github.com/LimiNode/optionx_cpp/pull/219) DB-R2 | [#218](https://github.com/LimiNode/optionx_cpp/pull/218) | [`d8491f92`](https://github.com/LimiNode/optionx_cpp/commit/d8491f92e7bd7c9ac34f1a76b54a00fdfb8b5f26) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49817002125), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49817001921) |
| [#220](https://github.com/LimiNode/optionx_cpp/pull/220) DB-R3 | [#219](https://github.com/LimiNode/optionx_cpp/pull/219) | [`2aab3bee`](https://github.com/LimiNode/optionx_cpp/commit/2aab3bee8e2b28594589744cd9db97e91915884b) | [Windows](https://github.com/LimiNode/optionx_cpp/actions/runs/49828878977), [Ubuntu](https://github.com/LimiNode/optionx_cpp/actions/runs/49828878764) |

Each linked Actions run above had the specified PR head SHA and succeeded.
For DB-R3 the [measured commit](https://github.com/LimiNode/optionx_cpp/commit/a67b7a4f89f9c28237d6cb0984c9251c8a0514d9) precedes the report commit. See its PR for
final head, checks and cross-stack verification; the mixed local tree is
not itself a hosted CI revision.

Evidence: [public API audit](https://github.com/LimiNode/optionx_cpp/blob/0a64641441ecbed30e5725401607b03299f137f2/guides/public-api-usability-audit.md)
and [history audit, downstream use and projection review](https://github.com/LimiNode/optionx_cpp/blob/0a64641441ecbed30e5725401607b03299f137f2/guides/trade-record-db-audit.md).
The corrections were first exercised as failing regression tests on the
old implementation: stale UID ownership, conflicting and ambiguous
identities, long-duration history, projected status filtering, independent
pending/error flags and unvalued mixed money. DB-R3 also covers conflicting
same-instant balance snapshots, capital arriving in a portfolio and a close
with no recorded stake lock.

## Contract map

| Before | After | Migration or boundary |
| --- | --- | --- |
| Endpoint configuration mixed with authentication | `IEndpointConfig` -> `IPlatformConfig` -> `IAuthData` for authenticating endpoints | Pass ownership to `configure`. Acceptance is not login. Keep `configure_auth` for existing broker callers. `platforms::intrade_bar::Config` aliases `AuthData`. |
| Mutable fallback callbacks shared between instances | `BaseTradingApi` instance slots | Install callbacks on the owner and retain captures until delivery. No new concurrency contract. |
| Simulator implementation types under `platforms` | `platforms::simulator`, former names alias the same types | DTOs in `data/simulator.hpp`, core/config via `simulator.hpp`. SIM-4B adds the [manual facade](simulator-platform.md) in `platforms/SimulatorPlatform.hpp`. |
| Separate simulator price sides | `MarketPriceType` including distinct `REFERENCE` | Old spelling is an alias. Stable SIM codes BID/ASK/MID/REFERENCE = 0/1/2/3 are not ordinal casts. LAST and UNKNOWN are not simulated source sides. |
| Configured `payout_ppm` | Optional `double payout` ratio on rules/defaults | Unset inherits; zero is explicit. Reject negative, nonfinite and scaled values at or above 2^63. Scale to ppm once, round half up in binary64. Integers remain authoritative in the ledger and result evidence. |
| Positional simulator setup | `simulator::Config`, named account, identity, execution, policy and sources | Time fields keep explicit integer units. Use `initial_balance_minor` and account precision. No public chrono or builder. |
| 32-bit physical IDs | `optionx::TradeId` (uint64) through requests, results, histories, signal links, ID providers, sorting and existing receipts | Rebuild consumers; preserve integer precision. `signal_id` stays 32-bit and is shared by legs. Positive trade `unique_id` is single-owner; use different values or leave unset. |
| Recyclable trade counter, OXTR/OXSR v1 | High-water mark, v2 payloads and metadata; same 64-bit minute + low ID key | Explicit copy only. Low zero is valid. Full-ID collision is an atomic conflict, not overwrite. No extra index, public composite key or hash. |
| `upsert` one snapshot | `upsert` or `upsert_batch` in one transaction | One result per input, empty on rollback. Enqueue success is not a commit. |
| Query fields mixed with page controls | `TradeRecordSelection` shared by `TradeRecordQuery` and `TradeStatsQuery` | Put time, zone, filter and optional stale projection under `selection`. Keep `ascending`, `limit` and `offset` on lists only. Raw by default; no 24-hour expansion. |
| Nested include/exclude | Flat positive and `excluded_` lists | Use `platform_types`, `account_types`, `account_ids`, `trade_currencies`, `signal_names`, `signal_ids`. Currency means the denomination of the trade. |
| `TradeStatsConfig` filtering, `TradeStatsSelection` | Shared selection, `metrics` and independent `group_by` | `get_stats` returns status and `stats`. `summarize` consumes a vector with the same query. Full calculators still exist. Clock arrays are vectors; request before indexing. |

## C++17 usage

Use `<optionx_cpp/simulator_api.hpp>` on the simulator stack.
The [full offline example](https://github.com/LimiNode/optionx_cpp/blob/4f816ac081c380d5a2cf37cfa44fd36b73a50f23/examples/simulator_api_contract_example.cpp)
validates policy, drives virtual time, sends a standard `TradeRequest`
through the SIM-4A mapper and observes the callback and balance. The
[configuration consumer](https://github.com/LimiNode/optionx_cpp/blob/4f816ac081c380d5a2cf37cfa44fd36b73a50f23/tests/platform_config_test.cpp)
uses a test endpoint. Neither requires a network or a new runtime.

```cpp
using namespace optionx;
platforms::simulator::Config config;
config.identity.instance_id = "example-instance";
config.identity.account_id = 11;
config.identity.run_id = "example-run-1";
config.account.account_id = "paper-account";
config.account.currency = CurrencyType::USD;
config.account.money_decimals = 2;
config.account.initial_balance_minor = 100000;
config.execution.response_delay_ms = 100;
config.policy.defaults.payout = 0.75;
```

Use `<optionx_cpp/storages.hpp>` on the history stack. Here `db` is open;
the [complete example](../examples/trade_record_db_example.cpp) reserves
two IDs and calls `db.upsert_batch({closed, second})` before reading.
[Selection and paging](history-query.md) and [statistics](history-statistics.md)
describe the defaults, cost and error contracts.

```cpp
optionx::TradeRecordQuery page;
page.selection.start_ms = 1704067200000LL;
page.selection.stop_ms = page.selection.start_ms + 7LL * 86400000;
page.selection.time_field = optionx::TradeRecordTimeField::CLOSE_DATE;
page.selection.filter.trade_currencies = {optionx::CurrencyType::USD};
page.selection.filter.excluded_symbols = {"BTCUSD"};
page.limit = 20;
const auto rows = db.find_records(page);
if (!rows.ok()) throw std::runtime_error(rows.message);

optionx::TradeStatsQuery query;
query.selection = page.selection;
query.group_by = {optionx::TradeStatsGroup::SYMBOL, optionx::TradeStatsGroup::SIGNAL_NAME};
const auto result = db.get_stats(query);
if (!result.ok()) throw std::runtime_error(result.message);
for (const auto& entry : result.stats.by_symbol) {
    std::cout << entry.first << " " << entry.second.winrate
              << " " << entry.second.total_profit << '\n';
}
```

These are two independent snapshots, not a transaction spanning both calls.
Both select by close time. For orders placed that week use `PLACE_DATE`
instead. The default `AUTO` prefers placement, not closing time.
For counts across currencies, set `query.metrics = {optionx::TradeMetric::WINRATE}`
and omit the currency predicate. Monetary reports require valuation.

## Migration and local checks

[Copy procedure and rollback](history-migration.md). An independent
[fixture writer](../tests/support/history_v1_writer.cc) compiled against
`84b8b2de` created separate v1 trade and signal test environments.
MSVC 19.44 Debug and MinGW GCC 15.2 Release both migrated those copies,
including the link, reopened the results, checked wide allocation and
preserved the SHA-256 of both source data files. No user paths were used.
The first v2 reservation after copy is 2^32, not the next visible row.
A copy needs native v1 layout, exclusive offline paths, temporary space
and explicit host cutover. It does not repair previously lost history or
atomically switch two MDBX environments.

DB-R3 locally passed 55 statistics, 39 trade DB, 18 serialization,
15 signal DB and 5 migration tests plus the DTO-only C++17 consumer
on **each** compiler. CI constructs v1 bytes; the old binary fixture
test is opt-in. The 11th consecutive example invocation saw 22 trades,
20 on the page, net profit 270.6 across the full selection.

A detached checkout combined simulator head `4f816ac0`, the audit and
DB-R3 code via checked patches, not a merge. Both local toolchains
passed the same 132 checks, 2 ID, 3 configuration, 15 policy, 22 core,
56 market data and 16 SIM-4A tests (246 total), 5 C++17 consumers and
4 simulator examples. The compiled and reference policy checksums were
61016000. An additional local MinGW consumer passed ID 9007199254741009
through the SIM-4A callback, `TradeRecord`, upsert, shutdown, reopen,
ID lookup and symbol statistics. The virtual stake was 10, profit 7.5,
balance 1007.5, win rate 1. This was an explicit host write in a test,
not an automatic projection or a runnable simulator facade.

## Release comparison

[Baseline JSON](https://github.com/LimiNode/optionx_cpp/blob/0a64641441ecbed30e5725401607b03299f137f2/guides/benchmarks/trade-record-baseline.json)
and [v2 JSON](benchmarks/trade-history-v2.json) contain all 108 and 132
timed samples respectively. The comparison covers both query and storage
changes; it is not an isolated microbenchmark of a calculator. Format:
**old / new**. Median wall time in microseconds (lower is better):

| Operation | 1k | 10k | 100k | 1M |
| --- | ---: | ---: | ---: | ---: |
| Full ID | 39 / 33 | 44 / 41 | 50 / 42 | 73 / 81 |
| 20-row page | 1948 / 585 | 19740 / 4205 | 245450 / 37377 | 2929148 / 384100 |
| Close window | invalid / 755 | invalid / 6473 | invalid / 59705 | invalid / 592680 |
| Broker upsert | 1899 / 1240 | 16383 / 6520 | 172140 / 61465 | 2019970 / 608994 |
| Win rate | 4807 / 743 | 28832 / 7660 | 273334 / 69108 | 4193745 / 708503 |
| Symbol + strategy | 4998 / 855 | 28931 / 8060 | 272791 / 77503 | 4319345 / 802619 |
| Hour + second of day | 5297 / 2766 | 28528 / 9568 | 275463 / 77171 | 4382287 / 759371 |
| Equity + drawdown + free funds | 4968 / 1244 | 28445 / 11861 | 270036 / 124350 | 4160587 / 1226548 |
| Full meta (42 reports) | 274380 / 90879 | 394789 / 168961 | 1717383 / 954274 | 17227207 / 9824030 |
| Compact (42 buckets) | n/a / 1018 | n/a / 9027 | n/a / 87845 | n/a / 939830 |
| Full standalone report | n/a / 4601 | n/a / 29083 | n/a / 254043 | n/a / 2634495 |

Maximum process peak working set in MiB, including memory-mapped pages:

| Operation | 1k | 10k | 100k | 1M |
| --- | ---: | ---: | ---: | ---: |
| Full ID | 9.2 / 9.1 | 9.2 / 9.2 | 9.2 / 9.1 | 9.2 / 9.2 |
| 20-row page | 10.7 / 9.5 | 24.8 / 12 | 124.9 / 36.5 | 1157.7 / 281.6 |
| Close window | invalid / 9.8 | invalid / 14.7 | invalid / 63.7 | invalid / 553.7 |
| Broker upsert | 11.1 / 9.8 | 24.6 / 14.6 | 126.1 / 63.7 | 1165.3 / 553.7 |
| Win rate | 16.4 / 9.7 | 29.2 / 14.6 | 150.4 / 63.6 | 1365.5 / 553.7 |
| Symbol + strategy | 16.2 / 9.7 | 29.2 / 14.6 | 150.4 / 63.6 | 1364 / 553.7 |
| Hour + second of day | 16.2 / 15.6 | 29.2 / 20.6 | 150.4 / 69.6 | 1365.6 / 559.6 |
| Equity + drawdown + free funds | 16.2 / 9.9 | 29.2 / 16.1 | 150.4 / 77.8 | 1365.5 / 691.6 |
| Full meta (42 reports) | 253.1 / 265.3 | 270.7 / 281.5 | 433.8 / 441.2 | 1944.7 / 1953.2 |
| Compact (42 buckets) | n/a / 9.7 | n/a / 14.6 | n/a / 63.6 | n/a / 553.7 |
| Full standalone report | n/a / 17 | n/a / 28.9 | n/a / 145.1 | n/a / 1311.7 |

- The old four statistics requests each materialized the selection and
  computed a full report. The compact API avoids unrequested work. Use
  the new `full` row to compare identical full-report workloads, not to
  infer that the full calculator got the entire win-rate speedup.
  `compact` contains the same 42 independent buckets as the full meta
  experiment but not 42 sets of charts. Its cost is not interchangeable.
- `sizeof(TradeStats)` fell from 5,631,488 to 1,488 bytes on this ABI.
  `sizeof(TradeMetaStats)` stayed 344, excluding vector contents. One
  seconds array formerly occupied 5,529,600 inline bytes. It now costs
  zero unrequested and 6,220,800 dynamic bytes when selected because
  each bucket also holds net profit. A full meta query still builds 42
  full reports; its peak **increased** by 8.5 MiB at 1M and 12.2 MiB at
  1k. Use compact groups for counts and money, not full meta by default.
  ID lookup at 1M measured 73 vs 81 microseconds; no speedup claimed.
- Snapshot decodes are **derived**, not hardware I/O counters. Both ID
  lookups decode one row. The midpoint page used to decode N; it now
  decodes 541 / 5041 / 50041 / 500041, finishing the last minute plus
  one row of lookahead. Broker upsert scans N and rereads one owner
  in v2 (N before); it avoids an all-row copy, not a full scan. The
  analytics cases all decode N. Repeated in-memory reductions do not
  imply repeated database scans.
- The old close window returned 0 of 20 at all sizes, decoding 0 / 0 /
  0 / 172860 unrelated rows. New exact close scans decode N and return
  all 20 in order. Never compare the old failure as a latency win. No
  additional secondary index was justified without a workload target.

### Reproduce

Windows 11 x64, Xeon E5-2696 v3, local SSD, GCC 15.2 MinGW Release
`-O3 -DNDEBUG`. Three fresh child processes per case. Time excludes
open, preparation, validation and JSON encoding; includes selection,
calculation or the single upsert transaction. No cache flush. Working-set
high-water marks before and after the operation are not heap deltas or
a prediction for other machines. No significance claim from three trials.

Use the [baseline driver](https://github.com/LimiNode/optionx_cpp/tree/fb50d52067631742978501b8f10eb2b697a1cb79)
and [new driver](../tests/benchmarks/trade_history_benchmark.cpp)
in separate builds with `OPTIONX_BUILD_TESTS=ON`. In a **fresh** scratch
directory per schema, run `trade_history_benchmark prepare 1000` once,
then `trade_history_benchmark winrate 1000` and repeat for `id`, `page`,
`close`, `broker`, `groups`, `clock`, `equity`, `meta`, `compact` and `full`.
Repeat at 10000, 100000 and 1000000. Only fixture creation relaxes
durability. The old target is `trade_record_benchmark` and lacks the
last two cases. Its incorrect close window exits 2. Do not select real
histories. Synthetic placements are one per second, duration three days,
four symbols, three strategies, alternating +1 / -2 USD: expected win
rate 0.5, net -N/2, realized drawdown N/2+1. Session transitions, DST,
same-time events and FX are covered separately by deterministic tests.
