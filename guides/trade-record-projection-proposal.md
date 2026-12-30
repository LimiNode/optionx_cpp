# TradeRecordDB Projection Proposal

Status: design only, separate approval gate. No TradeRecordDB implementation,
record codec, live platform, retry or source outbox mutation is proposed in
this PR. Related: [7E-A](trading-system-batch7e-a.md) and
[delivery contract](trading-system-batch7e.md).

## Existing Surface

`storages/TradeRecordDB.hpp` and `storages/TradeRecordDB/TradeRecordDB.ipp`
own the target connection. `upsert_no_lock()` opens its own writable
transaction, selects/allocates a `uint32_t` trade ID, maintains record/UID/trade
indexes, and commits. Wrapping public `write()` or `upsert()` in an external
guard does not enlist those writes. Keep these standalone APIs compatible.

`data/trading/TradeRecord.hpp` has binary codec version 1, `uint32_t trade_id`,
`int64_t account_id`, numeric/string broker IDs, native currency and public
double amounts. TS trade IDs are wider and source-local. An unchecked cast or
hash cannot establish durable identity. `unique_id` and broker matching are
legacy facilities, not a substitute for source identity.

## Target Identity And Mapping

Proposed target-owned logical tables in the **same TradeRecordDB environment**:

| Table | Key / value |
| --- | --- |
| Projection manifest | Dataset identity, schema, codec, rebuild generation, source namespace and validated source coverage |
| Physical mapping | Length-prefixed `(source namespace, canonical physical trade ID)` to allocated target trade ID, original account/scope and immutable request/operation binding |
| Applied event receipt | `(generation, consumer ID, notification ID)` to exact envelope bytes or collision-checked digest plus exact canonical payload, source event/revision, target receipt ID/revision |
| Physical projection head | Canonical physical identity to latest accepted physical revision, financial evidence and target record revision |
| Logical group projection | Separate group identity/outcome record; never a fabricated extra physical trade |

Allocate a positive target `uint32_t` ID transactionally, retaining the full
canonical identity in mapping. Exhaustion fails closed; no wrap/reuse. A
separate dataset is the simplest default isolation from legacy records. A
reviewed mixed-dataset migration may share an allocator but must not bind an
existing record based on email, amount/time, broker ID alone or a lossy ID cast.

Populate `TradeRecord` from the persisted intent/request, historical physical
snapshot and settlement. Preserve original account ID (checked signed range),
native amount/currency and proven numeric/string broker identity. Never source
these from current registry aliases, current FX, current account settings or
current broker queries. Retain the canonical fixed-point money, valuation and
provenance in target metadata because the legacy record alone cannot encode
all those facts. The record's double fields are a one-way projection.

Some group notifications carry references rather than a complete request.
The source must provide a versioned immutable export bundle with the validated
referenced facts before target application. Fetch/validate it outside the
target writer; do not hold two independent environments in one supposed UOW.
The missing export-bundle API is an explicit implementation prerequisite.

## Financial Evidence And Ordering

`PHYSICAL_SETTLEMENT_CONFIRMED` confirms persistence of an observation. It can
represent UNKNOWN evidence, not a final financial outcome. Inspect the
settlement's evidence/terminality, physical identity/revision and native money;
the event label alone is insufficient. UNKNOWN must not become LOSS, REFUND,
CANCELLED, zero profit or a completed-group result.

UNKNOWN followed by SETTLED updates the **same** physical mapping using the
later canonical physical revision and proven evidence. Older UNKNOWN delivery
after settlement must not overwrite a terminal record. Observations and their
receipts remain retained even when they no longer change the current view.
Group notifications update group history only after validated complete terminal
roster evidence and logical completion; they never settle members twice.

The outbox `aggregate_revision` is not blindly comparable across unrelated
aggregate types. The adapter must extract the appropriate canonical physical
revision from the historical payload and store it separately from target and
series revisions. Equal revision with different identity/evidence is conflict.
Conflicting terminal financial evidence requires operator-visible diagnosis,
not last-writer-wins.

## Proposed Apply Transaction

1. Validate envelope schema, source/dataset/generation, canonical references,
   immutable export bundle, evidence and all numeric range conversions.
2. Lock the target owner and open its existing writable transaction.
3. If an exact event receipt exists, return its durable receipt as DUPLICATE.
   Different bytes under that identity are CONFLICT, with no writes.
4. Verify/create the exact physical mapping and compare its projection head.
   Apply an allowed newer revision, or record a verified stale no-op without
   regressing the head. Incomparable/conflicting revisions abort.
5. Update record plus every normal record index, mapping/head and durable
   event receipt inside that one transaction. A stale no-op still needs its
   own durable receipt. Commit once.
6. Only after target commit return APPLIED/DUPLICATE and the exact durable
   receipt for source ACK in a separate TS UOW.

This requires a narrow internal transaction-aware TradeRecordDB repository
operation preserving its existing locking/index contracts. Do not call
unconditionally committing `upsert_no_lock()` from the new apply path. A new
DB engine, generic repository framework or unconditional public upsert is not
needed. An unsupported event remains pending; failure is not an ACK.

## Crash, Legacy And Rebuild

Before target commit: record and receipt both absent/unchanged. After target
commit but before source ACK: identical redelivery returns the saved receipt
without another record change. During ACK: source either retains or removes
the pending entry atomically. No transaction spans MDBX source, target or broker.

Legacy records have no target receipt and cannot be treated as applied outbox
events. Default migration creates a new projection generation/dataset without
rewriting legacy rows. Any optional adoption needs authoritative identity
bindings, collision audit and an explicit compatibility migration; an old
`uint32_t` ID match is not proof.

Rebuild creates a new consumer/dataset generation, exports canonical facts at a
defined watermark, verifies all references and coverage, commits a new target
manifest, then switches readers explicitly. Source ACKs for an old generation
must not suppress delivery to an empty rebuilt target. Existing 7E-A consumer
registration covers future transitions only; historical export/backfill is a
separate prerequisite, not silently provided by that registration. Preserve old
target generations until cutover validation and retention approval.

## Acceptance And Open Decisions

Required offline tests: target commit rollback, duplicate exact receipt,
same-ID conflicting bytes, account/source collision, TS IDs beyond `uint32_t`,
allocator exhaustion, stale UNKNOWN after terminal, UNKNOWN -> SETTLED,
conflicting terminal evidence, target commit before source ACK/restart,
multi-account groups, unsupported schema, legacy isolation and interrupted
rebuild/cutover. No live credentials or broker requests.

Review before code: export-bundle shape/availability, separate vs mixed legacy
dataset, bounded exact-receipt retention, target schema/index names, consumer
generation naming, and crash-safe backfill coverage. These are not settled by
the existing fake history target tests.
