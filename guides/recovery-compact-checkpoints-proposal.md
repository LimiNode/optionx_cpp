# Compact Recovery Checkpoints Proposal

Status: design only. No history is truncated; existing SeriesProgression,
RiskAdmission, checkpoint codecs and financial authority remain unchanged.

## Problem And Boundary

Operation discovery indexes do not bound complete startup. The canonical
recovery path loads historical chains; `durable_readiness()` compares every
completion with every recovered operation. Admission startup audits rebuild and
compare projections. `SeriesCheckpoint` stores receipts and used intent IDs/
keys; owner hydration rebuilds their maps. Risk hydration retains terminal
reservation keys. Group outbox validation loads the current full checkpoint.
Copying these owners on settlement can also grow with history.

Optimize only after measuring discovery, audit, owner hydration, serialized
checkpoint bytes, outbox validation and memory separately. Do not remove audits,
omit terminal keys or weaken duplicate checks to meet a latency target.

## Proposed Next Contract

Separate immutable canonical facts/dedup indexes from a bounded active owner
checkpoint. Versioned checkpoint identity includes owner ID, account/risk
bindings, exact state revision, canonical watermark, active roster and revision,
money metadata, MM codec/version/payload, schema and generation. It contains
only current progression plus unresolved evidence; it does not pretend that
old idempotency identities ceased to exist.

Historical settlement/intent/reservation deduplication becomes an exact durable
point-lookup contract, updated atomically with progression/checkpoint. On replay,
equal historical payload returns DUPLICATE before revision checks; a conflicting
payload returns CONFLICT even after thousands of later operations. No Bloom
filter, TTL, bounded in-memory cache or digest alone can replace that proof.
Reservation IDs and canonical account aliases never recycle.

Pure standalone owners remain usable without MDBX. A later adapter could stage
an exact durable dedup result and bounded transition, validate expected revision,
commit facts/checkpoint/dedup in one UOW, then publish the owner state. Do not
inject mutable DB access into policy modules or turn a borrowed callback into
an unbounded historical read under an owner lock.

For outbox verification, propose an immutable bounded **completion receipt**
binding roster/evidence, series/MM IDs and exact completion revisions. Validate
this receipt against canonical completion instead of loading a growing current
checkpoint. Existing physical historical anchors are precedent, not automatic
authorization to change the group contract. Migration must preserve old envelope
identities and verification of already-pending notifications.

## Trust And Migration Gate

During explicit maintenance, validate full legacy revision chains, terminal
evidence, all historical idempotency keys and owner metadata. Build shadow
checkpoint/dedup generation, compare it with canonical recovery, and publish its
manifest atomically. Crash exposes either the old or the complete new generation.
Unknown versions, missing entries, disagreement or interrupted publication keep
admission closed. A trusted-generation contract must specify writer ownership,
cross-process exclusion, invalidation and future integrity audits before startup
can skip the full historical audit.

Deletion/archival is a separate retention decision. Source history cannot be
removed while recovery, projection backfill or external receipt verification
still depends on it. Compaction is not permission to forget unresolved risk.

Required review evidence: 1k/10k/100k fixed-outstanding comparisons, exact duplicate
and conflicting replay after compaction, crash at every publication boundary,
legacy fallback, account aliases, pending FX, UNKNOWN -> terminal, reset while
exposure remains, outbox pending/ACK preservation, concurrent writer rejection,
and cost of commit as well as startup. No implementation is authorized here.
