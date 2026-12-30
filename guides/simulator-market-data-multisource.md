# Simulator Market Data SIM-3C: Multi-Source Contract

Status: reviewed contract (#207); first offline implementation merged in #208
as `84b8b2de31de540b6dc7b6d926505882c743ab13`.
This document extends the offline SIM-3A / SIM-3B contract. The implemented
subset and remaining gates are listed below. No SIM-4,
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

The contract distinguishes three identities:

- `subscription_identity` identifies the logical binding, including the source
  key and instrument subscription. It is not changed by a transport reconnect.
- `subscription_generation` identifies one binding incarnation. A new bind or
  subscription creates a new generation; generation values are never reused.
- `ready_epoch` identifies one `READY` phase within a generation. Every
  `DISCONNECTED -> READY` transition increments it, including a reconnect to
  the same provider object.

The subscription identity, generation and READY epoch are stored on every
accepted observation and in the opening/settlement provenance. A late callback
from an old identity, generation or READY epoch is rejected before touching
the quote book. None of these values is silently rebound during replay.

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
sequence, source key/subscription identity/generation/READY epoch, observation
ID and fixed-point value.

The contract uses five distinct times:

- `economic_expiry_time`: the contract time whose quote determines the
  outcome. This is not extended by bounded waiting.
- `source_quote_time`: the provider timestamp of the quote, normalized under
  the selected clock/skew policy.
- `owner_receive_time`: the owner-clock time at which the callback is accepted.
- `wait_deadline`: the owner-clock limit for accepting late evidence,
  calculated as `economic_expiry_time + bounded_wait_ms` with checked
  arithmetic.
- `finalization_time`: the owner-clock time at which a terminal or
  `UNRESOLVED` result is durably committed.

```text
source_quote_time <= economic_expiry_time
owner_receive_time <= wait_deadline
owner_receive_time <= current_owner_time
```

For the standard as-of-expiry policy, a quote with
`source_quote_time > economic_expiry_time` is never eligible to calculate the
outcome at expiry, even when it is received before `wait_deadline`. Bounded
waiting permits late delivery of pre-expiry evidence, not look-ahead after the
economic expiry. An accepted late observation still requires
`owner_receive_time <= wait_deadline` and `owner_receive_time <=
current_owner_time`.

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
`READY` transition establishes the new epoch. In the current SIM-3
implementation, `generation` is assigned by `bind()` and a
`DISCONNECTED -> READY` transition does not change it; the fresh observation
requirement is the effective epoch boundary.

The future SIM-3C implementation makes that boundary explicit: a new binding
or subscription creates a new `subscription_generation`, while every
reconnect `READY` transition increments `ready_epoch` inside that generation.
Callbacks must match both values in addition to the subscription identity.
On disconnect, cached quotes are not eligible for a later event, and reconnect
requires a fresh observation for the new READY epoch.

Callbacks from a prior identity, subscription generation or READY epoch, after
binding teardown, after the decision deadline, or conflicting with a finalized
result are rejected without changing the trade. Router remains the owner of
provider callback lifetime; binding teardown fences the generation before
reading the owner clock or releasing its route and never reads a destroyed
clock or provider from a retained callback. Each binding records its owner
clock time at bind and unbind. An as-of selection may use a generation only
when it was bound at or before the receive cutoff and was still bound at that
cutoff; a generation removed at the exact cutoff is unavailable. This keeps
the equal-timestamp rule explicit: observations delivered before an owner
advance are eligible, while a teardown performed first at the same owner time
is not retroactively visible. After finalization, later same-time teardown
cannot repaint the existing result. The clock callable must remain valid
through binding shutdown/destruction. A throwing or regressing teardown clock
blocks the book, never grants a historical quote or restores ingress.

Direct replay callers can use timed `bind`/`unbind` overloads. Untimed overloads
use the last observed owner-time watermark; they cannot infer a later wall
clock. Binding lifetimes consume two timestamps per bounded generation, not a
second unbounded event registry. Reverse generation lookup excludes bindings
created after the requested cutoff, for both legacy and planned sources.
Thus a coarse core advance after a late detach/rebind processes an earlier
deadline using the same evidence as a stepwise advance. A detach at/before the
deadline still leaves strict sticky exposure unresolved, even if a replacement
generation supplies a price.

## Sticky Source And Settlement

Opening records `open_source_key`, `open_subscription_identity`,
`open_subscription_generation`, `open_ready_epoch`, side, scale, observation
ID, source/receive times, compatibility profile and selection policy revision.
The default `STICKY_SOURCE_STRICT` settlement policy requires the same source
key, subscription identity, subscription generation and READY epoch. A
reconnect therefore leaves the trade unresolved unless the host explicitly
chooses a reconnection policy.

| Settlement policy | Requirement |
| --- | --- |
| `STICKY_SOURCE_STRICT` | Exact source key, subscription identity, subscription generation and READY epoch; default and current SIM-3 behavior. |
| `STICKY_SOURCE_RECONNECT` | Same stable source key; a new READY epoch only after a fresh observation and an explicit continuity record. A new subscription generation requires a separately proven binding continuity. |
| `EXPLICIT_CROSS_SOURCE` | Different source only when compatibility profile, side/scale rule and settlement policy authorize it; retain both provenances. |

`EXPLICIT_CROSS_SOURCE` is not a fallback default. Without proof of settlement
compatibility, the result is `UNRESOLVED`, not LOSS, REFUND, CANCELLED or a
settlement using the first numerically available tick. Exposure remains governed
by existing simulator state. Once terminal, no later source can repaint price,
outcome, P&L or callback.

## Bounded Waiting And Late Evidence

The host may configure a finite owner-time deadline:

```text
wait_deadline = economic_expiry_time + bounded_wait_ms
```

The addition is checked for integer overflow; overflow rejects the timing
configuration and fails closed without evaluating a quote. This is not a
sleep. During the window opened exposure remains reserved and the result is not
finalized. A quote is eligible only when its `source_quote_time` is at or
before `economic_expiry_time`, its `owner_receive_time` is at or before
`wait_deadline` and `current_owner_time`, and all source, generation,
compatibility and as-of rules pass. At the deadline the host records terminal
settlement or `UNRESOLVED` and stores `finalization_time`.

The zero-wait SIM-3 policy sets `wait_deadline` equal to
`economic_expiry_time`, preserving its existing behavior and rejecting
post-expiry arrivals. A late pre-expiry observation may finish a trade only
while it is not finalized and all three timing inequalities pass. A tick after
an `UNRESOLVED` or terminal result is reconciliation evidence only and cannot
mutate history. Any future manual or reconciliation action needs a new
idempotent event identity and explicit policy.

Opening has its own source deadline and never uses a settlement-time fallback.
Missing opening evidence is failed-open; missing settlement evidence preserves
exposure. These outcomes are not interchangeable.

## Deterministic Replay Contract

The harness supplies an ordered script:

```text
status(source, subscription_generation, ready_epoch, READY|DISCONNECTED, receive_ms)
tick(source, subscription_generation, ready_epoch, source_ms, receive_ms,
     side, scale, value, observation_id)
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
7. The current SIM-3 bind generation remains stable across reconnect, while
   every READY phase requires a fresh observation.
8. Future SIM-3C reconnect increments `ready_epoch`, checks both generation and
   epoch, and rejects old callbacks.
9. Strict sticky settlement becomes `UNRESOLVED` on disconnect; explicit
   same-source reconnect policy is tested separately.
10. Cross-source settlement succeeds only under an explicit compatible profile.
11. A late pre-expiry tick received before the deadline may settle an open trade.
12. A post-expiry tick is rejected for as-of settlement even when received
    before the deadline.
13. Missing evidence at the deadline becomes `UNRESOLVED` without look-ahead.
14. Contradictory ticks, duplicate/replay observations and zero-wait behavior
    are deterministic and idempotent.
15. Deadline arithmetic overflow fails closed.
16. Late evidence cannot repaint a terminal result or notify twice.
17. Exact script replay produces byte-equivalent provenance and outcomes.

## First Implementation (Offline)

Public include remains `<optionx_cpp/simulator_market_data.hpp>`. Existing
single-source `bind(symbol, max_age)`, two-argument selectors and aggregate
initializers remain supported. Explicit multi-source use requires:

```cpp
using namespace optionx::platforms;
auto book = std::make_shared<SimulatorQuoteBook>();
SimulatorSourcePlanEntry primary{1, "EURUSD.raw", SimulatorPriceSide::REFERENCE, 2, 10};
SimulatorSourcePlanEntry backup{2, "EURUSD.alt", SimulatorPriceSide::REFERENCE, 2, 20};
if (!book->configure_sources("EURUSD", {primary, backup},
        SimulatorSourcePolicy::FALLBACK_ON_SOURCE_FAILURE))
    throw std::invalid_argument("source plan");
// Providers 1 and 2 must already be registered with the existing Router.
SimulatorMarketDataConfig first{optionx::market_data::MarketDataProviderId{1},
    primary.provider_symbol, "EURUSD", primary.side, primary.price_decimals, 100};
first.source_priority = primary.priority;
SimulatorMarketDataConfig second{optionx::market_data::MarketDataProviderId{2},
    backup.provider_symbol, "EURUSD", backup.side, backup.price_decimals, 100};
second.source_priority = backup.priority;
// Create two scoped SimulatorMarketDataBinding instances with these configs,
// the same book, Router and owner clock, retaining both provider objects.
// Use book->asof_selector() in the existing SimulatorCore constructor.
// Append bounded_wait_ms to SimulatorExecutionConfig, e.g. {0, 0, 100, 16, 100}.
```

`configure_sources()` freezes a bounded plan before binding. It sorts by
explicit priority, rejects duplicate keys/priorities and permits only the
`identity-v1` profile with identical side and decimals across the plan. The host
asserts that provider symbols describe the same canonical instrument. No scale
conversion, implicit midpoint substitution or cross-source settlement is
implemented. Unknown profiles fail closed. The first implementation supports
PRIMARY_ONLY and FALLBACK_ON_SOURCE_FAILURE, not FALLBACK_AFTER_DEADLINE.
An unbound/unobserved primary, or a READY primary with missing/stale/malformed
data, is not proof of source failure. Only an observed non-READY status or
explicit teardown permits fallback. Selection retains the ordered source keys,
priorities, policy name/revision and failure reasons in opening evidence.

Binding generation is never reused. Every non-READY -> READY transition starts
an explicit epoch; repeated READY while already ready does not. Observations
carry source key, provider symbol/instance, subscription identity, generation
and epoch. `observe(generation, epoch, tick)` rejects mismatched tokens before
changing evidence. Exact replay IDs/bytes are duplicates; conflicting bytes
block the book. Locally generated IDs and A -> B -> A behavior remain supported.

The existing Router tick/status DTOs have **no upstream transport-epoch field**.
They are ordered owner-loop observations: the binding assigns the current
epoch at callback ingress. It does not claim to authenticate the origin of an
untagged provider tick internally retained across reconnect. A host introducing
an additional observation queue must capture generation/epoch at ingress and
use the explicit-token overload on replay, never relabel an old observation
with the current epoch. Providers remain responsible for their ordered callback
contract. Old subscription handles, dead bindings and stale explicit epoch
tokens are rejected; no Router/provider API has been changed.

`asof_selector()` receives `(symbol, price_time_ms, receive_cutoff_ms,
opening_quote)`. Opening selects by priority. Closing selects the exact opening
generation/epoch directly, so primary recovery cannot displace an opened
backup. STICKY_SOURCE_STRICT is the only implemented settlement policy;
reconnect/cross-source continuity authorization is deferred. The two-argument
legacy selector retains zero-wait selection; multi-source closing/waiting must
use the explicit as-of selector to preserve source selection and late evidence.
Zero-wait timing is unchanged. The explicit epoch check also closes a gap in
the older single-source implementation: a disconnect/reconnect could previously
settle with a fresh tick merely because the binding generation was unchanged.
Strict settlement now rejects that epoch change on both selector paths. This
is an intentional fail-closed enforcement of the reviewed sticky contract,
not authorization to infer continuity from a reused provider object.

Positive `bounded_wait_ms` collects evidence until the deadline, rather than
finalizing on the first arriving price. The existing core calendar schedules
one settlement at that deadline, with no polling, sleep or new scheduler.
The economic `expiry_ms` stays fixed. Both the binding and core freshness
limits are evaluated against economic expiry, not finalization time.
`wait_deadline_ms` and `finalization_ms` are separate trade facts;
`settlement_ms` remains actual successful finalization time and is absent for
UNRESOLVED. Exposure and active slots remain occupied throughout waiting and
after UNRESOLVED. The response delay begins at finalization. All expiry + wait
+ response arithmetic is checked before reservation. A coarse clock advance
still evaluates the calendar event at its own deadline; later receives cannot
leak into it. At equal owner time, the host's observation-before-advance order
determines which evidence exists, and is part of the replay script.

Tests in [simulator_market_data_test.cpp](../tests/simulator/simulator_market_data_test.cpp)
exercise actual Router paths with two fake providers plus explicit-token replay:
priority, enabled/disabled fallback, missing/stale primary, sticky backup,
disconnect/reconnect, stale epoch/identity, teardown/rebind, late pre-expiry and
post-expiry prices, inclusive deadline, coarse advance, zero waiting, overflow,
shutdown exposure, no repaint/duplicate callback, and byte-equivalent replay.
Existing side/scale, bounds, callback lifetime and integer-ledger tests remain.
Replay fixes provider-instance identities in its script; live runtime instance
IDs are not silently rebound to replay instances. No new durable schema or
history store is introduced.

Space remains bounded by existing lifetime event/binding budgets plus a bounded
source plan. Selection scans bounded source/event lists, O(B^2 + E) per decision
in the worst case, plus bounded key/provenance copying. No unbounded history is copied. All operations
remain owner-thread confined, and the host owns Router/provider lifetime.

## Remaining Gates

The first implementation needs independent review and exact-head Windows/Ubuntu
CI before merge. Deferred policies need their own compatibility/continuity tests;
the full future matrix is not a claim of implemented cross-source settlement.
Later extensions must use existing Router/provider ownership, owner-thread
dispatch and fixed-point simulator money rules. It must not add a second ledger,
scheduler or source registry duplicating those contracts.

Related: [SIM-3A/SIM-3B](simulator-market-data.md), [SIM-2](simulator-core.md),
[MarketDataRouter](market-data-router.md).
