# TradeRecordDB audit

Current behavior below is pinned to `84b8b2de`. This report is historical:
implementation branches should document their own supported contracts. See
[API audit and PR order](public-api-usability-audit.md). All records are synthetic.

## Reproduction and corrections

| Case | Baseline observation | Minimum correction / test |
|---|---|---|
| Replace UID 50 with 51, same ID and minute | `find_by_uid(50)` masks a stale pointer, but after reopening, `upsert` of another order with UID 50 overwrites trade 10. Reproduced through both `write` and `upsert`. | In one write transaction remove the old mapping even without a key move; erase only its owner; recheck the pointed-to record before reuse. Inject an existing stale pointer in a separate fixture. |
| Two legs of signal 99 | The index is single-valued. Without an explicit ID, UID 12 plus contradictory broker ID 402 replaced 401. | Use distinct physical IDs; multiple rows may share `signal_id`. Reject conflicting correlations atomically, never use a signal as a physical key. |
| Broker ID on accounts 7001 and 7002 | A partial record with account 0 matched the first wildcard and erased the known account. | Explicit ID wins. Otherwise only an unambiguous broker match with proven account/platform/environment can select an existing row. Ambiguity is an error. Stream candidates; do not copy all rows. |
| Non-indexed time | A 3-day gap yielded success with no records for a real close window. 24 h is not an invariant. | Exact cursor scan for SEND/OPEN/CLOSE and unindexed placement. Keep minute bounds for AUTO and positive PLACE. Test CLOSED, HALF_OPEN, reverse order, page boundaries and zero expansion. |
| Status correction | Excluding CHECK_ERROR returned a corrected CHECK_ERROR. Including it lost the stale row because the terminal anchor was filtered out first. | Apply time and non-state filters, project copies, apply state predicates, then paginate. No ledger rewrite. Explicitly turn off `fix_stale_status` to inspect raw facts. |
| Error/pending flags | With two wins, one pending and one error, totals were 2, 2, 3, 3 for (errors,pending) = 00,01,10,11. Pending had no effect. | Expect 2, 3, 3, 4. Win rate stays 1; result rate uses selected population. Pending contributes neither money nor a streak break. Errors break streaks only when included. Match meta selection too. |
| FX | Two profits of 8 USD and 8 EUR were treated as 16, even with USD base and no rate. Invalid rates could produce NaN. | Native single-currency queries are valid. Reject missing/invalid conversion for monetary aggregation. With USD/EUR = 0.5 expect 24 USD. Counts alone require no FX. Preserve timestamp-aware callback, direct and inverse conversion and balance policy. |
| Sequence | `reserve_trade_id_no_lock` wraps after UINT32_MAX and only skips live indexed rows. Reservations and erased rows have no tombstones. `clear` explicitly resets to 1 in the existing test. | A breaking DB-R1 change, not a local UID fix: persist a non-recycling 64-bit high-water mark including reservations, deletions and clear. Test exhaustion, restart and migration. |
| Empty versus error | An open empty store returns SUCCESS and no rows; after shutdown it returns NOT_OPEN. `find_records_vector` discards the status, `count` may return zero on error. | Keep compatible shortcuts, use status-bearing operations in examples and new code. Do not retry on empty as if it were an error. |

The focused MinGW baseline added six DB tests to the original suite: five
failed and the status test passed (22/27 overall). Two new MSVC calculation
tests failed before correction. These are local results, not CI assertions.

## Identity and migration scope

- `trade_id` identifies a physical snapshot within one history. Zero means
  unassigned. `signal_id` is a separate one-to-many parent. `unique_id` is an
  optional user correlation, not an allocator or a global external ID.
  `option_id` and `option_hash` are broker evidence, scoped to the account;
  `account_id` is the configured account, not the financial risk scope.
- Current tables: snapshot by biased Unix minute and ID; user UID to composite;
  **already uint64** ID index key to composite; metadata. The 64-bit composite
  is internal. Keep `(uint64_t(bias_minutes(minute)) << 32) | uint32_t(id)`.
  ID `2^32` has a valid zero low word. Sparse import, timestamp correction or
  replay means two IDs separated by `2^32` can share a minute. Check the
  destination's **full** ID before deleting the source, moving any index or
  calling `insert_or_assign`. Return conflict and roll back. Never hash.
- Width inventory: `data/trading` request, result, result query, record, filter,
  signal links, event DTOs, `utils/trade_id.hpp`, `BaseTradingApi` provider,
  execution component/queue, Intrade facade and parser, bridge serializers,
  trading-system receipt, handoff, DTO mapping and persistence boundaries.
  Audit numeric JSON beyond 2^53 and signed compatibility returns; a broker
  order ID or a string canonical execution ID must **not** be mechanically
  widened. Test the actual supported aggregate consumers.
- OXTR v1 stores uint32; OXSR v1 stores a uint32 vector and SignalRecordDB
  has a uint32 reverse key. Version records and metadata explicitly, including
  signal links. Refuse silent in-place conversion. Migrate a retained snapshot
  to a new empty destination, rebuild indexes, verify counts, IDs, timestamps
  and next-ID floor; reopen before switching. A v1 next value alone cannot
  prove no wrap or clear; require an explicit safe floor for history no longer
  observable. No cross-environment atomicity. Old binaries must never write
  the migrated destination. Use synthetic v1 fixtures, never user databases.

## Consumer inventory

Checked OptionX includes, tests and examples; the DB example uses reservation,
`upsert`, timestamp reads and queued lookup. Tests use `assign_trade_uid`,
direct `write`, range, day/time-zone, count/erase and status-bearing reads.
The [storage guide](api-and-header-contracts.md) describes the compatibility
surface. Searched available C++ sources of MegaConnector2, mgc-platform, mgc,
MegaRouter, mgc_bot_v1, TradeDataHub and tradeup_bo_arb excluding bundled
OptionX/dependency copies. No direct OptionX `TradeRecordDB` consumer was found
there. This is not a claim about closed or unindexed applications.
The older mgc_bot_v1 `AppLoopComponent.hpp` assigns `unique_id` using
`trading_db::BoTradesDB::get_trade_uid()` in `libs/trading-db/.../bo-trades-db.hpp`;
that SQLite class also has `RequestConfig` and `get_trades`. It is not the
OptionX class, nor evidence that a same-named method has equivalent semantics.
No removal of compatibility methods is justified by this search.

## Target usage

Proposed, not available at the audit baseline. Keep `upsert` for snapshots,
add `upsert_batch` with all-or-nothing semantics and reserve `write` for callers
with a known ID. An accepted `enqueue_upsert` only transfers ownership of work;
its callback reports completion during `process`, `flush` or `shutdown`.
Direct reads return the existing status/message pattern.

```cpp
optionx::TradeRecordQuery page;
page.selection.range_mode = optionx::TimeRangeMode::HALF_OPEN;
page.selection.start_ms = start_ms;
page.selection.stop_ms = stop_ms;
page.selection.filter.excluded_symbols = {"X"};
page.limit = 20;
auto records = db.find_records(page);
if (!records.ok()) throw std::runtime_error(records.message);

optionx::TradeStatsQuery q;
q.selection = page.selection; // no page limit, no second filter
q.group_by = {optionx::TradeStatsGroup::SYMBOL, optionx::TradeStatsGroup::HOUR};
auto result = db.get_stats(q);
```

Every dimension is a flat positive/negative pair; exclusion wins, dimensions
AND together. Currency means the trade's denomination; it is not proof of
the account balance currency. Preserve the existing timezone, selection and
numeric bounds, including an explicit zero. Request independent axes, not a
Cartesian product. Reuse the standalone algorithms; counters can stream while
realized curves, ties, free funds, streaks and portfolio valuations require
ordered event handling. Do not sort money by placement time.

## Release baseline

[Raw samples](benchmarks/trade-record-baseline.json) from
[the standalone C++17 driver](../tests/benchmarks/trade_record_benchmark.cc).
Windows 11 x64, GCC 15.2 MinGW `-O3 -DNDEBUG`, local SSD. Three fresh
processes per case, one timed operation per process, median wall microseconds.
Includes record selection and calculation, excludes opening, fixture creation,
validation and JSON encoding. No cache flush; not cold-read measurements.
Peak is process peak working set (not allocator bytes); pre-query peak is
reported separately. `decoded_rows` counts snapshot decodes predicted by the
known keys and code path, **not** physical page reads. For all-history
selection it is N, even with limit 20. ID lookup reads one snapshot.
The old broker lookup loads N rows and returns the last matching identity.
The old close scan sees no candidates up through 100k. At 1M its coarse
window includes 172,860 irrelevant rows. It returns 0/20 at every size:
a failure, not a speedup.

| Operation | 1k | 10k | 100k | 100k maximum peak MiB |
|---|---:|---:|---:|---:|
| ID | 39 | 44 | 50 | 9.2 |
| Page of 20 | 1948 | 19740 | 245450 | 124.9 |
| Close (wrong: 0/20) | 28 | 32 | 55 | 9.2 |
| Broker upsert | 1899 | 16383 | 172140 | 126.1 |
| Win rate | 4807 | 28832 | 273334 | 150.4 |
| Symbol and strategy | 4998 | 28931 | 272791 | 150.4 |
| Time of day | 5297 | 28528 | 275463 | 150.4 |
| Equity and drawdown | 4968 | 28445 | 270036 | 150.4 |
| Full meta | 274380 | 394789 | 1717383 | 433.8 |

Additional 1M run (same setup, median microseconds): ID 73, page 2,929,148,
incorrect close 187,686, broker 2,019,970, win rate 4,193,745, groups
4,319,345, clock 4,382,287, equity 4,160,587, full meta 17,227,207.
Maximum full-meta peak was 1,944.7 MiB.

The four basic statistics cases intentionally do the **same full work** in
the old API. `sizeof(TradeStats)` = 5,631,488 bytes; seconds alone occupy
5,529,600. `sizeof(TradeMetaStats)` = 344, excluding vector contents. Four
symbols, three strategies, one platform/account type/currency/duration plus
24 hours and 7 weekdays produce 42 full summaries: 236,522,496 fixed bytes
before chart/map storage. The existing meta calculator makes one discovery
pass and one calculation per group over the same vector, not 43 MDBX scans.
A page materializes and sorts all matches before slicing. Profile exact close
scans against real latency requirements before adding a secondary index.

The baseline driver is deliberately archived as `.cc` outside automatic
test discovery: do not port its old DTOs or use it to time a new schema.
Build the [original benchmark target](https://github.com/LimiNode/optionx_cpp/tree/fb50d52067631742978501b8f10eb2b697a1cb79)
with `OPTIONX_BUILD_TESTS=ON` in Release (same library as `84b8b2de`).
Alternatively compile the archived source against that version. In a **fresh** scratch working directory run `trade_record_benchmark
prepare 1000` then invoke the executable separately with `id`, `broker`,
`page`, `close`, `winrate`, `groups`, `clock`, `equity` and `meta` instead of
`prepare`. Repeat for 10000 and 100000 (optionally 1000000). Only synthetic
fixture creation requests non-durable mode. An incorrect close page reports
`exact:false` and exits 2. Compare exit codes before comparing speed.
Rows alternate +1 and -2 USD, one placement per second and a 3-day duration;
expected win rate 0.5, P&L -N/2, realized drawdown N/2+1. Keep DST and
simultaneous-close assertions in the focused tests, not in the timing loop.

## Review of the #210 projection proposal

[Proposal at review](https://github.com/LimiNode/optionx_cpp/blob/e16573395a2056e5a7d1fbc9936162d1a952d8fc/guides/trade-record-projection-proposal.md).
This is a cost model, **not an implementation or measured MDBX page count**.
For one new physical event, excluding normal record/index writes:

| Layout | Point reads with manifest check | Writes | Storage / migration |
|---|---:|---:|---|
| Separate manifest, mapping, head, receipts, groups | 4 | 3 on create, 2 on update | Two canonical keys per trade. Head updates leave immutable mapping untouched. Separate manifest schema. |
| Combined mapping + head, namespaced manifest, receipts, groups | 3 | 2 on create or update | One fewer key per trade and lookup, but rewrites binding bytes on revision. Shared metadata only if explicitly versioned and independently addressable. |

Prefer the combined binding/head if profiling supports it. Current singleton
allocator metadata must not be overwritten with a manifest. Retain a separate
manifest when independent generation switching needs it. Index exact
length-framed source namespace + physical identity; allocate a full target
TradeId (not a truncated source ID). Keep logical group outcomes separate
from physical snapshots to avoid counting both. Retain receipts keyed by
source event identity with revision and semantic evidence; a head alone
cannot recognize conflicting replays of old events. Receipt space grows
with events and needs a proven replay floor before pruning.

Within **one target transaction**, validate the generation and receipt,
compare immutable account/operation binding and head revision, update
snapshot and indexes, binding/head and receipt. Reject conflicts.
UNKNOWN -> SETTLED updates the same row. A late UNKNOWN cannot regress it,
including after restart. Acknowledge source only after commit; lost ACK
replays the receipt, never the broker submission. Rebuild in a new generation
from verified source coverage, validate all links and counters, then switch
explicitly. Legacy records without proven mapping remain independent.
No lossy hash, timestamp, UID or broker-ID heuristic establishes canonical
ownership. No atomicity across source/target environments or external calls.
