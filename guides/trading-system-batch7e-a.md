# Trading System 7E-A: Transactional History Outbox

Status: offline implementation slice merged in PR #206 as `7eecf84a`;
exact-merge Windows/Ubuntu smoke passed. Public include:
`<optionx_cpp/trading_system.hpp>`. The approved
[7E-0 contract](trading-system-batch7e.md) remains the design baseline. This is
not a production facade, broker-command queue, TradeRecordDB mirror or 7E-B.

## Enablement And Ownership

The four new tables share the existing TradingSystemStorage connection and
UnitOfWork transaction. No nested independently committed writes are used.
Before admitting work, a durable-history host calls
`register_history_consumer(source_namespace, consumer_id)` and commits the UOW.
Source identifies the durable source dataset; consumer identifies the logical
target dataset, not a process/thread/object. Neither may be recycled. Both are
nonempty UTF-8, at most 128 bytes without NUL. Up to eight consumers may be
registered before publication. After first publication, source and consumer set
are immutable. Equal registration is idempotent; late consumers, deletion,
rebuild and backfill require a separate protocol and are rejected here.

For compatibility, legacy environments without a manifest are not enabled.
Enabling covers only new eligible transitions; replaying historical settlements
does not synthesize notifications. A missing manifest with an existing sequence
is an integrity error. New durable-history deployments must enable before
trading; no production bootstrap silently makes that choice for the host.

## Schema And Codec

The base storage schema remains v1; the outbox extension has its own v1 manifest
and `optionx.ts.notification/v1` codec. Unknown versions fail closed.

| Table | Key / value | Writer |
| --- | --- | --- |
| `ts_outbox_meta` | `config`: version/source/consumers; `sequence`: unsigned counter; `physical:<event_id>` / `completion:<event_id>`: immutable v1 historical binding anchors | Registration / transition UOW |
| `ts_outbox` | Compact lookup digest of notification ID / immutable envelope with full ID | Transition UOW |
| `ts_outbox_pending` | Compact consumer digest + `/` + 20-digit sequence / full notification ID | Transition / ACK UOW |
| `ts_outbox_acks` | Compact notification digest / full envelope and target commit receipt | ACK UOW |

`record_physical_settlement()` publishes `PHYSICAL_SETTLEMENT_CONFIRMED` after
validated canonical writes. It snapshots physical account/risk/broker/operation
identity, native money and persisted valuation. Logical group completion
publishes `EXECUTION_GROUP_COMPLETED` after terminal aggregation and projections;
it carries immutable roster key/digest, terminal evidence index reference,
logical outcome and series/MM revisions. References remain in the retained
source environment. No growing SeriesCheckpoint receipt list or arbitrary MM
payload is copied. This is not a self-contained backup/export format. Later
valuation facts remain canonical and are referenced by logical completion;
they do not add another v1 notification type. Arbitrary journal labels publish
nothing; duplicate transitions never publish again, including after ACK.

Each newly published group completion has one compact immutable anchor shared
by all consumers in `ts_outbox_meta`, committed in the canonical completion
UOW. It binds the canonical journal identity and exact group payload, including
series ID/revision, MM instance/revision, roster digest and terminal index.
Reads and ACK compare the envelope against this historical anchor, then check
the referenced canonical facts and terminal evidence for every roster member.
The current series/MM revisions may be greater than their anchored revisions;
progressing later groups does not invalidate an old delivery. Mere existence of
another projection at a high enough revision is never proof of ownership.

Each physical settlement notification has a separate immutable anchor committed
in the same physical-settlement UOW. It retains the exact settlement record,
physical-trade snapshot and physical revision at publication, plus the complete
journal event (including payload, type, schema and timestamp). The journal payload may be the empty `ExecutionRecovery`
payload or the versioned `PlatformReceipts` payload containing
`platform_receipt_key`; neither writer format is rewritten. Reads and ACK verify
the historical snapshot, canonical immutable settlement and physical identity.
The current physical projection may have a greater revision after
`EXECUTION_UNKNOWN -> SETTLED`; immutable identity must remain compatible and a
known broker ID may not disappear or be replaced. At equal revisions the entire
current snapshot must still match. This is historical evidence,
not permission to accept a substituted settlement or trade.

No old canonical record, journal payload or envelope is rewritten. Legacy
environments without outbox remain unchanged, with no backfill. Pre-corrective
Draft physical/group envelopes lacking an anchor fail closed (STORAGE_ERROR); they cannot
be certified from current projections or silently regenerated. Any migration of
such experimental data requires an explicit historical-evidence protocol.
Unknown anchor versions are UNSUPPORTED_SCHEMA. No new table or public method
is introduced by this extension.

Canonical encoding is compact default nlohmann JSON with lexicographic UTF-8
object keys, no whitespace, strict UTF-8 and integer/string numeric facts, no
floating-point or binary values. Decoding must re-encode to exactly the stored
bytes. Identity uses the approved length-prefixed tuple. Source is an additional
target binding: receipts must be scoped by source AND notification ID. The
existing mdbx-containers XXH3 hasher produces `xxh3-64/v1:<unsigned decimal>`.
This is an integrity hint, not a cryptographic equality/authentication proof:
duplicate apply and ACK compare full immutable bytes. Canonical event type/key
are capped at 128 bytes; existing canonical table key limits may impose a lower
bound in small-page environments and fail the containing UOW. Compact outbox
lookup keys support those environments even with 128-byte consumer IDs. A hash
collision is CONFLICT, never identity equivalence or silent deduplication.
Credentials never belong in payloads.

Envelope budget is 16 KiB including metadata; pages are at most 64 events and
1 MiB. Physical anchors are capped at 32 KiB on both write and read; their
additional bounded storage is one journal event and payload per physical fact,
independent of consumer count. No history/progression copy is added.
Validation, serialization, size and storage errors poison the whole UOW,
including staged canonical writes and other consumers. Cursor paging reads
only the requested consumer range, at most one page plus one candidate. No
transaction survives the returned owned snapshots. An insufficient byte budget
for the first event is INVALID_ARGUMENT, not a false empty queue. Corrupt index,
foreign binding, existing ACK or unsupported codec returns an error without a
partial page. Point reads retain immutable delivered evidence.

## Delivery Protocol

One existing owner serializes each consumer. Finite pages are driven through
existing owner/TaskManager contracts; this slice adds no scheduler, callback
queue, thread or generic event bus.

```text
read bounded source page, close transaction
  -> target validates immutable envelope
  -> target projection + receipt commit together
  -> APPLIED or equal durable DUPLICATE returns receipt
  -> new source UOW records ACK and removes pending entry
```

RETRY, CONFLICT, UNSUPPORTED, exception or shutdown leaves pending evidence.
Shutdown stops new delivery, finishes any target commit already underway, then
commits ACK within owner lifetime or leaves it pending. UOW destruction rolls
back. No target/user code runs inside the source write transaction.

`ProjectionReceipt` contains source, consumer, notification ID, exact envelope
(including canonical reference/version/digest), target receipt ID and nonzero
target revision. ACK checks all bindings and immutable previous ACK equivalence,
then atomically inserts ACK and removes only that consumer's pending entry.
It cannot change physical/series/MM/risk state. The caller attests target
durability; the source cannot prove another store committed. A fabricated
receipt violates the API contract. No distributed transaction is claimed.

The offline test consumer uses an independent MDBX environment, fixed source
and consumer binding, and projection plus full-envelope receipt in one target
transaction. It rejects stale/conflicting revisions; equal replay is durable
DUPLICATE. It is not promoted to a production projection API or TradeRecordDB.

## Fault Matrix

| Boundary / fault | Expected durable state |
| --- | --- |
| Before canonical UOW | Existing state; no notification |
| Append before canonical commit / destruction | Canonical writes and notification both roll back |
| Invalid/oversize envelope, corrupt/unsupported manifest | Whole UOW fails, no partial fact |
| Canonical commit before delivery / restart | Identical bytes and identity pending |
| Before target commit | Projection and receipt both absent; pending retry |
| Target commit before ACK / restart | One effect; durable duplicate on replay |
| ACK staged before commit / shutdown | No durable ACK; evidence remains pending |
| ACK committed before shutdown / restart | No pending redelivery; envelope queryable |
| Conflicting receipt, payload or consumer | No ACK / pending deletion |
| Unknown codec, dangling index | Typed error, no partial page |
| Independent consumers and accounts | Independent ACK; original account/risk preserved |
| Logical completion and duplicate replay | One event with progression, no history copy |
| Item, byte and ID limits | Bounded page / fail-closed rejection |

Tests model crashes by closing transaction/environment scopes at exact
boundaries. They are offline transaction tests, not OS power-loss/fsync
certification. No real/demo broker or credentials are involved.

## Costs And Remaining Gates

Growth is linear in events times consumers: at most eight immutable envelopes,
pending entries and later ACKs per eligible fact. ACK keeps a full envelope
copy, roughly doubling delivered payload storage. Retention/compaction is not
implemented. One bounded group-payload anchor per completion is shared by all
consumers; it contains neither the series receipt list nor arbitrary MM state.
Append costs O(consumers * envelope bytes), not O(series history).
Paging takes O(log pending + page) cursor work and O(page bytes) memory, not a
bound on complete runtime startup.

TradeRecordDB target-record/receipt atomicity, trade-ID mapping and migration
remain separate review gates; its writes are unchanged. 7E-B and compact owner
checkpoints remain unimplemented. Existing startup audits/hydration still
depend on historical size. IntradeBar, callbacks, retries, kurlyk, MetaTrader,
MegaConnector, releases and live trading are outside this PR.
