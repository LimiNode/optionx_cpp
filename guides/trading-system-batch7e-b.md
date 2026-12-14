# Trading System 7E-B: Shadow Recovery Discovery

Status: Draft implementation for independent review. Supported include:
`<optionx_cpp/trading_system.hpp>`. No production bootstrap switch, broker
submission, new execution owner, scheduler or checkpoint truncation.

## Authority And Reuse

`ExecutionRecoveryManager::recover()` and `durable_readiness()` remain the
canonical procedures. Recovery chain parsing was extracted without changing
its validation rules so explicit migration can reuse it inside the same writer
transaction. The new API is **shadow discovery**, not permission to submit,
release risk, complete a group, or skip canonical hydration.

The existing admission scope index remains responsible for financial admission.
It does not retain an exact journal revision for every operation, has no
account-isolated operation page, and excludes PREPARED operations. Therefore it
cannot supply the requested discovery contract. It is not replaced or copied.
Existing journal point lookup and MDBX `for_each_range()` are reused. Existing
pending outbox ranges are unchanged.

## Schema And Keys

One additive named table, `ts_recovery_index`, in the existing connection.
Minimum named-table capacity is normalized to 32. Existing canonical schemas
and standalone storage public calls retain their types and behavior for legacy
stores without this opt-in index.

| Key family | Meaning |
| --- | --- |
| `!manifest` | `optionx.ts.recovery-index/v1`, version 1, generation, index revision, entry count, journal sequence watermark |
| `h\|operation` | Exact canonical journal key, event ID, revision, operation/group/trade/account/scope identities |
| `o\|scope\|account\|operation` | Nonterminal operations, including PREPARED |
| `b\|group\|operation` | Group-local cleanup references |
| `p\|scope\|account\|group\|operation` | Members whose group has no durable logical completion |
| `c\|group` | Exact canonical completion bytes |
| `v\|scope\|account\|settlement` | Immutable native settlement awaiting valuation, bound to physical account/scope |

Numeric key components use 20 decimal digits; operation IDs are bounded to 128
bytes, client IDs to 256, indexed operation facts/valuation entries to 16 KiB.
Aliases are not rewritten. Existing account/risk ownership remains canonical.

`INCOMPLETE_GROUPS` returns **member candidates**, including nonterminal
members, not a claim that every member is terminal. A consumer must load the
immutable roster and authoritative settlements before completing any group.
This conservative set includes terminal physical groups awaiting completion.

## Atomicity And Migration

Canonical journal append, native settlement write and valuation resolution
update the derived table inside their existing UOW. Logical completion removes
group candidates in that same transaction; an unresolved operation remains in
the outstanding set even if a contradictory completion is encountered.
The head hook checks supported operation-extension version, identity, increasing
event ID, revision continuity, transition and broker-ID stability using the
canonical rules. Any failure poisons the whole UOW.

Every committed UOW increments the index revision and seals the manifest.
The first index hook in a UOW checks the original manifest entry count before
changing any index rows; an unrelated write cannot reseal an already missing
or extra row as if it were correct.
Generation changes only on explicit rebuild. This invalidates cursors even for
settlement-only changes with no new operation event. No external effect occurs
inside this transaction.

Legacy stores do not enable the index automatically. The caller invokes
`unit.rebuild_recovery_index(expected_generation)` and commits. Rebuild loads
the complete history, validates all operation revision chains, reconstructs all
families, and atomically publishes the next generation. Default expected
generation 0 is for a legacy store; later rebuilds require the current value.
Abort/crash before commit exposes no partial generation. Rebuild is a blocking
maintenance operation with history-dependent memory, not a paginated migration.
Unknown manifest versions fail closed; no automatic deletion/repair.

Construction retains the full admission audit and additionally compares an
enabled recovery index to reconstructed canonical facts. A process-local
verified generation is published only after audit or rebuild commit. Missing,
stale, foreign, malformed and extra rows are rejected by the full comparison.
Startup never trusts a bare head or a watermark alone. An invalid admission
audit also blocks shadow discovery.

Between audits, count/watermark checks detect missing/extra rows and each
returned reference is point-validated. Arbitrary same-count external tampering
outside the requested range can require an explicit/startup full audit. This
is another reason the shadow API is not financial authority. Applications must
not mutate `ts_*` tables through the exposed connection.

## Paging And Cost

Queries require explicit nonzero account and risk scope, at most 64 items and
1 MiB. Cursor binds generation, index revision, watermark, category and owner
prefix. Concurrent canonical commits invalidate it; restart a scan from its
first page. One storage owner serializes writers and page reads with the
existing mutex. Independent storage objects/process writers are not supported.

Each page uses a scoped MDBX range and bounded point reads, without loading
operation history. `max_bytes` bounds returned primary index/fact payloads;
at most one candidate lookahead and fixed manifest/head/metadata checks add
read overhead. It is not a physical disk-I/O cap. Values are size-checked after
MDBX materializes them; arbitrary externally oversized corruption is not an
allocation-safe ingestion API.

Diagnostics count range `index_visits`, `index_point_reads`, canonical point
reads (including valuation/physical checks), metadata point reads, and actual
serialized value bytes returned by these reads, including repeated reads and
lookahead. Absent point reads count as calls with zero value bytes. MDBX tree
pages, keys, cache misses and OS disk I/O are not measured by these counters.

Discovery is approximately `O(log H + page * log H)` and page-bounded memory.
Full startup, migration, canonical discovery, reservations and owner hydration
remain history-dependent. The new startup audit adds work; no end-to-end
bounded-startup claim is made.

## Verification And Benchmark

`trading_system_batch7e_b_test` covers legacy/aborted migration, rollback of
canonical append plus head, account/scope isolation, bounded pages and stale
cursors, missing/foreign/stale rows, revision gaps, generation/version errors,
real physical settlement before group completion/restart, native pending FX,
valuation-resolution rollback, aborted/restarted generation publication,
unrelated writes after index damage, and history-independent outstanding scans.
It also rejects unsupported operation extensions and backdated event IDs before
they can publish a head that canonical restart recovery would reject.
The dedicated consumer compiles through the supported aggregate in strict C++17.
Windows/Ubuntu workflows build and execute both targets.

Enable `OPTIONX_BUILD_RECOVERY_BENCHMARK=ON` in a **Release** build. The
`trading_system_recovery_benchmark` executable has explicit prepare/measurement
modes. `tools/run-recovery-benchmark.ps1` runs fresh processes, retains JSONL
evidence, and bounds the known quadratic readiness experiment with a clearly
reported censored timeout. Preparation and untimed serialized-table inventory
are excluded from reported component latency. Startup audit is never disabled.
See [benchmark results](recovery-benchmark-results.md) for workload limitations,
measured values and the distinction between row inventory and actual reads.

Compact owner state and historical deduplication are a separate
[proposal](https://github.com/LimiNode/optionx_cpp/blob/227988ba/guides/recovery-compact-checkpoints-proposal.md)
in Draft PR #210, not implemented here.
