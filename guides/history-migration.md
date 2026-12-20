# Physical trade IDs and offline history v2

The supported C++17 entry point is `<optionx_cpp/storages.hpp>`. Rebuild all
consumers together: DTO layouts and provider function signatures changed.
This is a storage revision, not a broker protocol or Trading System journal
revision. No implicit upgrade, downgrade, database merge or online migration.

| Identity | Scope and representation |
| --- | --- |
| `TradeId` | Unsigned 64-bit physical ID in one history. Full zero is unassigned. Independent histories need external namespacing. |
| `signal_id` | Unchanged unsigned 32-bit signal; many requests/trades can share it. A linked trade belongs to at most one signal in one signal store. |
| `unique_id` | Signed caller correlation. In trade history a positive value identifies at most one physical request; use different positives or zero for split trades. Signal history independently allows repeated user IDs. |
| `account_id` | Existing signed local account ID, not a provider type or portfolio key. No account renumbering. |
| `option_id` / `option_hash` | Provider identifiers with platform, account and realm context. Not proof of a global identity. |
| Primary key | Existing biased 32-bit Unix minute of the canonical timestamp followed by `uint32_t(trade_id)`. Internal only. No hash, no new record field. |

`TradeRecordDB::get_trade_id()` commits a reservation, even when nothing
later gets written. Assignment, reservation, explicit import and upsert use
the same persistent high-water mark. Removing rows, clearing the history
and restarting never reset it. Gaps are normal. Allocation returns zero on
failure or after `UINT64_MAX`, including after restart. The signed legacy
`get_trade_uid()` consumes its reservation but returns zero when not
representable; use `get_trade_id()` instead. Explicit caller-supplied IDs
are authoritative updates or imports, not proof of unused IDs. There is no
tombstone ledger: never manually reuse an old identity.

`on_trade_id()` still accepts a provider returning zero to request the
process-local generator. It is not persistent. To require a durable identity,
call `db.assign_trade_id(request)` before admission and stop if it fails.
`TradeRequest`, `TradeResult`, `TradeResultQuery`, `TradeRecord`, filters,
signal links, ID callbacks, statistic ordering and receipt lookups now
preserve full IDs. Use integer-capable JSON consumers; do not round-trip
through binary64. The file bridge keeps decimal strings.

JSON input requires an integer token in `[0, UINT64_MAX]`. Negative numbers,
fractions, floating representations (including `1.0`), booleans, strings,
null and overflowing literals are rejected before assigning DTO fields.
`TradeRequest`, `TradeResult` and `TradeResultQuery` allow zero for an
unassigned local ID. `SignalRecord::trade_ids` is an array of positive IDs
(possibly empty); physical journal facts, roster links and physical
notifications also require positive IDs. Handle a JSON exception before
calling `upsert`. A genuine imported `UINT64_MAX` is valid and permanently
exhausts automatic allocation; rejected inputs do not reserve anything.

The suffix can be zero. Different IDs separated by a multiple of 2^32
can share a suffix in different minutes. Within the same minute, both
insert and move check the destination and current full ID in the same
transaction as the indexes. `CONFLICT` leaves both owners intact. No
silent remapping, alternate suffix, overwrite or automatic resend.

## Copy, verify, then switch

1. Stop writers and close both stores. Back up the pair. Use the same
   native ABI and endianness as v1 (including v1 metadata padding).
2. Supply absolute paths to existing standard-layout source directories
   and **nonexistent** destination directories outside the originals.
   Use an exclusive local workspace; no other process may create the
   targets or manipulate paths during the copy. Custom table names,
   single-file environments and mixed schema versions are not supported
   by this copier. Standard v2 opens reject v1 or unknown metadata.
3. Check both results and counts; reopen the copies, sample records,
   compare references and verify application-specific cross-store links
   before explicitly switching the host paths. Do not mix v1 and v2
   writers or switch one half of a pair after a failed copy.
4. Keep the originals for rollback. To roll back before accepting new
   writes, point the old application at the originals. There is no v2 to
   v1 conversion for wide IDs.

```cpp
#include <optionx_cpp/storages.hpp>

bool copy_fixture(const std::filesystem::path& input,
                  const std::filesystem::path& output) {
    using optionx::storage::HistoryMigration;
    const auto trades = HistoryMigration::copy_trades_v1(
        input / "trades", output / "trades-v2");
    if (!trades.ok()) return false;
    const auto signals = HistoryMigration::copy_signals_v1(
        input / "signals", output / "signals-v2");
    return signals.ok(); // verify both copies before any host switch
}
```

Source DBIs open read-only. Each source cursor uses one snapshot.
Each copy writes to an exclusively created sibling `.migrating` directory
and rebuilds derived indexes from the canonical rows in one write
transaction. Count, duplicate IDs, positive UID ownership, conflicting
signal links, record version and canonical key are checked before
publication by directory rename. Reject conflicts for manual review;
do not infer the rightful owner from stale v1 indexes. A failed or
interrupted run can leave a staging directory; never use it as a history.
Inspect it offline, then retry with a fresh name. The two environments do
not share a transaction. No claims of atomicity with a broker or outbox.

OXTR v2 widens the ID immediately after magic/version. OXSR v2 keeps the
u32 link count and widens its elements and reverse-index keys. Standalone
record decoders accept v1 and v2, writers emit v2. Both metadata versions
become 2. Signal IDs and their counter are unchanged. Trade v2 stores a
full next ID; v1's padding is never interpreted as upper bits. The first
post-copy allocation is 2^32, above **all** possible v1 reservations,
including deleted and unobservable ones. Already overwritten v1 facts
cannot be reconstructed. Cost is a full scan plus index rebuild; budget
space for a second environment and transaction dirty pages.

## Reproduction

Run `history_migration_test` for constructed v1 payloads and negative cases.
For an independent fixture compile [the writer](../tests/support/history_v1_writer.cc)
against `84b8b2de` headers and its pinned dependencies, run it once in a
fresh test directory, then set `OPTIONX_SYNTHETIC_V1_FIXTURE` to the absolute
`synthetic-v1` path for the test. The test only reads that directory and
compares both original data files byte for byte. Never select user data.
