# Simulator Market Data SIM-3C: Multi-Source Contract

Status: design-only Draft for review. This document extends the offline SIM-3A /
SIM-3B contract; it does not change the current implementation. No SIM-4,
production scheduler, durable simulator history, broker adapter or Trading
System integration is authorized by this stage.

## Purpose And Non-Goals

SIM-3A/SIM-3B deliberately select one source for one instrument and use strict
as-of evidence with zero waiting and no fallback. Real hosts may have a primary
feed and explicitly compatible alternates. SIM-3C defines the identity, ordering,
provenance and finalization rules needed before adding that capability.

This contract does not define a generic quote aggregation engine, best-bid/best-
offer calculation, cross-source arbitrage, wall-clock scheduling, network
reconnection or a live broker position model. A future implementation remains
an owner-thread simulator adapter over the existing `BaseMarketDataProvider`,
`MarketDataRouter` and `SimulatorQuoteBook` contracts.

## Instrument And Source Identity

The host supplies one canonical simulator `instrument_key` and an ordered
source plan. A source plan entry contains:

| Field | Meaning |
| --- | --- |
| `provider_key` | Stable provider identity registered in `MarketDataRouter` |
| `provider_symbol` | Provider-native symbol, retained in evidence |
| `side` | `BID`, `ASK`, `MID` or `REFERENCE` |
| `price_scale` | Fixed decimal scale for integer conversion |
| `priority` | Explicit lower number wins among eligible sources |
| `compatibility_profile` | Versioned rule for source use at open/settlement |

`source_key` is the canonical tuple `(provider_key, provider_symbol, side,
price_scale, compatibility_profile)`, encoded with the deterministic
length-prefix rule used by the simulator evidence. A displayed symbol is not a
source identity. The source key is never silently rebound to another provider
object or symbol.

Every subscription lifecycle has a monotonically increasing `generation`.
Provider key and generation are stored on every accepted observation and in the
opening/settlement provenance. A late callback from an old generation is
rejected before touching the quote book. Generation numbers are not reused,
including after disconnect, binding destruction or replay.

## Priority And Fallback

Priority is evaluated only over sources whose status, observation and
compatibility checks are valid at the decision event. `SUBSCRIBED` is not
eligible; a source needs a fresh `READY` epoch and an accepted observation.
Equal priority is invalid, not a container-order tie-breaker.

The selection policy is explicit and versioned:

| Policy | Behavior |
| --- | --- |
| `PRIMARY_ONLY` | Use the first source only; no fallback. This remains the SIM-3 default. |
| `FALLBACK_ON_SOURCE_FAILURE` | Consider the next source only after an explicit non-READY/disconnect failure of the higher-priority source. |
| `FALLBACK_AFTER_DEADLINE` | Consider the next source only after a deterministic owner-time deadline. |

No fallback occurs merely because a source has a later tick, a different price,
or a better apparent result. The decision records the evaluated source plan,
selected source, rejected-source reasons and policy revision. Fallback is not
an implicit retry and does not call a broker.

If a source was selected for an open trade, priority is not reevaluated for
settlement. A secondary source must never silently close a trade opened on the
primary source. Settlement policy is a separate explicit choice.

## Quote Compatibility

Price compatibility is typed, not a numeric coincidence:

- The same side and fixed scale are compatible by identity.
- `REFERENCE` is not interchangeable with `BID`, `ASK` or `MID`.
- `MID` requires a valid bid/ask pair from the same source key and generation,
  with an explicit midpoint rule and non-crossed prices.
- A scale conversion is allowed only when declared by the compatibility profile,
  checked for integer overflow and rounded by its named rule. Original integer
  price, scale and converted value are all evidence.
- A different provider symbol, side, scale rule or profile is incompatible
  unless the profile explicitly versions that conversion.

Missing, stale, malformed, crossed or incompatible data fails closed. The
adapter must not substitute zero, current settings, floating-point formatting
or a hard-coded price.

## Clock, Skew And As-Of Evidence

The owner supplies one nonnegative UTC millisecond clock. Each observation
retains provider source timestamp, owner receive timestamp, owner event
sequence, source key/generation, observation ID and fixed-point value.

```text
source_timestamp <= owner_receive_timestamp <= decision_event_timestamp
```

An observation with a future source timestamp, future receive timestamp or
negative time is rejected. No wall clock, callback race or provider metadata
may move an observation into an earlier decision. SIM-3C does not introduce
automatic clock correction. A future bounded-skew profile must name its bound
and retain raw and normalized timestamps; the default remains `REJECT_FUTURE`.

For equal source timestamps, the last accepted value in that source generation
wins. A -> B -> A is three observations, not a historical duplicate. Replaying
the same observation ID and exact bytes is a duplicate; the same ID with other
bytes is a conflict.

## Readiness, Reconnect And Generation

Each source has an independent lifecycle:

```text
SUBSCRIBED -> READY -> DISCONNECTED -> READY
```

`READY` does not carry a price. The first accepted observation after every
`READY` transition establishes the new epoch. On disconnect, cached quotes are
not eligible for a later event. Reconnect increments generation and requires a
fresh observation.

Callbacks from a prior generation, after binding teardown, after the decision
deadline, or conflicting with a finalized result are rejected without changing
the trade. Router remains the owner of provider callback lifetime; binding
teardown invalidates before releasing its route and never reads a destroyed
clock or provider from a retained callback.

## Sticky Source And Settlement

Opening records `open_source_key`, `open_generation`, side, scale, observation
ID, source/receive times, compatibility profile and selection policy revision.
The default `STICKY_SOURCE_STRICT` settlement policy requires the same source
key and generation. A reconnect therefore leaves the trade unresolved unless
the host explicitly chooses a reconnection policy.

| Settlement policy | Requirement |
| --- | --- |
| `STICKY_SOURCE_STRICT` | Exact source key and generation; default and current SIM-3 behavior. |
| `STICKY_SOURCE_RECONNECT` | Same stable source key; new generation only after READY, a fresh observation and an explicit continuity record. |
| `EXPLICIT_CROSS_SOURCE` | Different source only when compatibility profile, side/scale rule and settlement policy authorize it; retain both provenances. |

`EXPLICIT_CROSS_SOURCE` is not a fallback default. Without proof of settlement
compatibility, the result is `UNRESOLVED`, not LOSS, REFUND, CANCELLED or a
settlement using the first numerically available tick. Exposure remains governed
by existing simulator state. Once terminal, no later source can repaint price,
outcome, P&L or callback.

## Bounded Waiting And Late Evidence

The host may configure a finite owner-time deadline:

```text
expiry_deadline = expiry_event_timestamp + bounded_wait_ms
```

This is not a sleep. During the window opened exposure remains reserved and the
result is not finalized. A quote is eligible only when receive time is at or
before the deadline and all source, generation, compatibility and as-of rules
pass. At the deadline the host records terminal settlement or `UNRESOLVED`.

The zero-wait SIM-3 policy sets the deadline equal to expiry, so post-expiry
arrival is not evidence. A tick after an `UNRESOLVED` or terminal result is
reconciliation evidence only and cannot mutate history. Any future manual or
reconciliation action needs a new idempotent event identity and explicit policy.

Opening has its own source deadline and never uses a settlement-time fallback.
Missing opening evidence is failed-open; missing settlement evidence preserves
exposure. These outcomes are not interchangeable.

## Deterministic Replay Contract

The harness supplies an ordered script:

```text
status(source, generation, READY|DISCONNECTED, receive_ms)
tick(source, generation, source_ms, receive_ms, side, scale, value, observation_id)
decision(OPEN|SETTLE, event_ms)
```

The same script produces the same selected source, generation, observation ID,
provenance, result state, P&L and notification sequence. Tests use no sleeps,
networking, random IDs, process time or unordered container iteration. Equal
receive-time event order is part of the explicit script.

Replay records policy revision, source plan, compatibility profile, clock/skew
rule and deadline. Replay never rereads current provider configuration or
current FX/account values.

## Required Contract Tests Before Implementation

1. Primary READY tick wins over a lower-priority eligible source.
2. Primary disconnect selects fallback only under an enabled policy and records
   the rejection reason.
3. A later or better-priced secondary tick does not displace an open primary.
4. Equal priority and source-key/provider-symbol rebinding are rejected.
5. BID/ASK/MID/REFERENCE incompatibility and scale overflow fail closed.
6. Source/receive/decision boundaries and future ticks are deterministic.
7. Reconnect requires READY plus a fresh observation; old callbacks cannot feed
   the new generation.
8. Strict sticky settlement becomes `UNRESOLVED` on disconnect; explicit
   same-source reconnect policy is tested separately.
9. Cross-source settlement succeeds only under an explicit compatible profile.
10. Expiry wait accepts evidence only within its deterministic deadline; zero
    wait rejects post-expiry arrivals.
11. Late evidence cannot repaint a terminal result or notify twice.
12. Exact script replay produces byte-equivalent provenance and outcomes.

## Implementation Gate

SIM-3C is complete only after independent review of this contract and matrix.
A later implementation must use existing Router/provider ownership, owner-thread
dispatch and fixed-point simulator money rules. It must not add a second ledger,
scheduler or source registry duplicating those contracts.

Related: [SIM-3A/SIM-3B](simulator-market-data.md), [SIM-2](simulator-core.md),
[MarketDataRouter](market-data-router.md).
