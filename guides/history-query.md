# Trade history: selection, pages and batches

Use `<optionx_cpp/storages.hpp>` and [the offline example](../examples/trade_record_db_example.cpp).
For v1 files read [the migration guide](history-migration.md) first. Use
[`get_stats`](history-statistics.md) with the same selection for an unpaged
report instead of aggregating a partial page.

## Primary operations

```cpp
optionx::TradeRecordQuery page;
page.selection.start_ms = start_ms;
page.selection.stop_ms = stop_ms;
page.selection.time_field = optionx::TradeRecordTimeField::CLOSE_DATE;
page.selection.filter.symbols = {"EURUSD", "GBPUSD"};
page.selection.filter.excluded_symbols = {"GBPUSD"};
page.selection.filter.trade_currencies = {optionx::CurrencyType::USD};
page.selection.filter.account_types = {optionx::AccountType::DEMO};
page.limit = 20;
auto result = db.find_records(page);
if (!result.ok()) throw std::runtime_error(result.message);
// A successful empty list is normal.
```

`upsert(record)` replaces a complete snapshot, not individual fields.
When `trade_id == 0` and a positive UID or scoped broker identity selects
an existing trade, the new snapshot may fill gaps but must confirm every
known identity field. Omitting or changing a positive UID, request hash,
signal, account, platform, account type, broker ID or hash, symbol, currency,
direction or option type returns `INVALID_ARGUMENT`. For example, a missing
signal cannot break the link to signal 99 before a later update claims 100.
For an intentional replacement, verify the owner and supply its physical
`trade_id`. A positive UID belonging to another trade still cannot be reused.

`upsert_batch({first, second})` applies that same rule in order, within one
MDBX write transaction.
The returned `StorageListResult<TradeRecord>` contains each normalized
snapshot in input order. Further rows see previous rows; a repeated ID
updates that same physical trade. The final snapshot wins. An empty batch
on a writable open DB is a successful no-op. On conflict, allocation,
serialization or commit failure no rows or provisional IDs are returned;
the transaction includes indexes and counter. A row validation message
uses a zero-based input index. Previously committed reservations are
outside this transaction. Use explicit IDs in bulk imports; broker-only
matching may scan the table for each row.

On a rejected single `upsert`, an automatic ID is not a reservation. The
error does not expose a provisional ID; an explicit input ID remains the
caller's. Check `ok()` before using the written snapshot. A slot conflict
does not skip a counter value or retry with another ID.

`enqueue_upsert` and other `enqueue_*` operations return queue admission
only. A successful enqueue can still yield a failed callback. The owner
calls `process()` to run pending work, or `run()` to delegate DB work to a
worker. Callbacks run during `process()`, `flush()` or `shutdown()` on
the caller. No extra queue, thread or transaction around broker calls.

## Broker history

For trades opened here, reserve a physical ID with `db.assign_trade_id(request)`
before submission. Carry that ID through the result and local snapshots, even
when the broker returns no ID. One signal can have multiple independent legs.
Neither a shared `signal_id` nor a user-supplied `unique_hash` is a lookup key.

For a sparse history row, set the verified platform, local account and
DEMO/REAL realm on the host. Pass only normalized, authoritative identifiers:

```cpp
row.account_id = account_id;
auto result = db.reconcile_history(row);
if (!result.ok()) throw std::runtime_error(result.message);
const auto physical_id = result.record.trade_id;
```

The explicit physical ID selects the owner first; a positive request UID can
select it next. A supplied broker key must not point at a different owner.
Unmatched keyed rows can create a new physical trade. Do not copy a broker
order number into the local ID. Within the same platform/account/realm:

- Intrade Bar history normally supplies numeric `option_id`. String-based
  adapters may supply only `option_hash`. When both are populated they are
  assertions about the same execution. If the second value is not a stable
  key, omit it when normalizing. A match on either key triggers validation
  of the other, not silent insertion (402/A + 403/B cannot imply 402/B).
  A changed symbol is conflicting evidence, not a new account scope.
- For SIM supply the complete mapper-generated `option_hash`, not a bare
  command number. Different runs or instances can reuse the same number.
  The adapter owns the encoding; storage treats the full key as opaque.
  An overlapping legacy numeric-only row needs an explicit physical ID or
  an already bound UID. A matching command number can corroborate that
  owner, but cannot select it or change its full key.
- No local, request or authoritative external key: reconciliation rejects the
  row. To inspect possible matches, use `find_records` with `OPEN_DATE`, a
  bounded time window and filters `platform_types`, `account_ids`,
  `account_types`, `symbols`, `order_types`, `min_amount` and `max_amount`.
  Even a single candidate is not proof: external trades and identical legs
  are possible. No heuristic writes, resubmission or signal-based deduplication.

On a match, missing identity fields are retained and known ones checked.
Local placement/send timing, bridge, strategy, group, user data and comments
stay local. Positive execution timestamps and stake, nonzero prices/payout,
known states, flagged balances (including zero) and supplied spread are
observations. Duration fills a gap. A financial result includes net profit,
even zero; supply its complete value. A stale nonfinal state or conflicting
settlement cannot replace a settled one. Deliberate corrections require a
verified full snapshot via explicit-ID `upsert`. Repeating a normalized row
does not allocate another ID or count profit twice.

Reconciliation and index updates run in one local write transaction. Broker
key verification scans the history without retaining all candidates. Ordinary
explicit-ID and matched UID snapshot writes stay indexed; no global broker
index, schema change, new background task or cross-platform transaction.

## Source changes

- Move `query.filter`, `start_ms`, `stop_ms`, `range_mode`, `time_field`,
  `time_zone`, `fix_stale_status` and `wait_status_sec` under
  `query.selection`. Leave `ascending`, `offset` and `limit` on the list.
  `TradeRecordSelection` has no page fields. Drop `coarse_expansion_ms`.
- `range_mode` is optional. No bounds (0,0) implies NONE. Otherwise the
  interval defaults to [start,stop). Explicit NONE always ignores bounds,
  CLOSED selects [start,stop], HALF_OPEN selects [start,stop). To request
  [0,0] explicitly use CLOSED. Reversed active bounds are invalid. Local
  ranges use UTC milliseconds, calendar fields use the selected time zone.
- Replace `symbols.include` / `symbols.exclude` with `symbols` /
  `excluded_symbols`. Replace `add_include(x)` with assignment or
  `push_back(x)`. Rename `platforms` to `platform_types`, `accounts` to
  `account_types`, `signals` to `signal_names` and `currencies` to
  `trade_currencies`. This filters native trade denomination, not an
  inferred balance currency. Account IDs and signal IDs remain independent.
- All positive lists allow every value when empty, otherwise any listed
  value. An exclusion always wins. Different dimensions combine with AND.
  Scalar thresholds stay optional (zero is a real threshold). Either
  `min_balance` or `max_balance` requires a known close balance. An explicit
  zero qualifies for inclusive bounds at zero; a missing balance does not.
  Without those bounds, missing balances do not exclude records. Clock
  predicates need a positive timestamp on that axis, not a fallback from
  another axis. An enabled equal-endpoint time-of-day window spans the day.
- Raw facts are now the default. Set `fix_stale_status = true` to project
  stale states using the latest terminal close of the time and non-state
  population, then apply both positive and negative state predicates.
  For CLASSIC an explicit positive close time takes precedence over
  open time plus duration. Two cursor passes use one snapshot. Neither
  updates the ledger.
- `write` requires an ID. Timestamp, range, day and today remain convenience
  reads over the canonical query. `find_records_vector` cannot distinguish
  errors from empty selections. Prefer `find_records` and check `ok()`.

## Ordering and cost

Order by the selected timestamp and then full trade ID, both in the
requested direction. Limit zero means no cap. AUTO means placement, send,
open, close, then zero. A positive placement range or AUTO ascending page
can use ordered index minutes. Sort the complete matching minute before
paging, not the low ID suffix. Skip whole buckets and stop when the page
is full. Space is output plus the largest matching minute. An extreme
burst inside one minute can still be large.

Other axes and descending pages scan the relevant range, retaining at most
offset + limit contenders when representable (otherwise all matches).
OPEN, SEND and CLOSE never assume a duration limit. Each call uses a new
snapshot; separate page requests during writes are not a stable cursor.
No extra index, clock-based identity or approximate close filtering.
