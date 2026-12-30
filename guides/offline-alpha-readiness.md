# Offline Alpha Readiness

Proposed milestone: **v0.1.0-alpha.1**, explicitly experimental/offline.
This is a checklist and version proposal, not authorization to create a tag,
release assets, publish a MegaConnector build or execute demo/live broker trades.

## User-Visible Capability Inventory

| Capability | Current boundary |
| --- | --- |
| Binary/fixed-outcome DTOs and platform APIs | Existing supported public aggregates; IntradeBar semantics/retries unchanged |
| Pure strategy filters, sizing, group aggregation, series and risk admission | Available C++17 components, not a turnkey production TradingSystem |
| MDBX journal, reservations, physical/logical settlement and offline recovery | Local atomicity and conservative unknown exposure; not broker/database atomicity |
| Durable history notification outbox | 7E-A merged in #206; fake durable consumer tested, real TradeRecordDB projection absent |
| Offline simulator policy/core | Integer ledger, deterministic manual clock, finite scenario budgets |
| Router quote integration | Explicit source identity, readiness/provenance; strict same-source settlement in SIM-3C |
| Existing storage/bridges/Router | Independent capabilities; supported entry points and lifecycle guides apply |
| Public SimulatorPlatform facade | [SIM-4B](simulator-platform.md): bounded manual DEMO, not a wall-clock or persistent trading service |
| Production TradingSystem facade | Not a release claim; SyntheticHost remains test support |

## Acceptance Checklist

- [ ] Public SimulatorPlatform config/API reviewed, no fake authentication.
- [ ] Minimal facade implemented through existing BaseTradingApi/platform lifecycle.
- [ ] Versioned instance/account/run/command identity tested across restarts and instances.
- [ ] Normal TradeRequest -> virtual execution -> TradeResult -> account query works.
- [ ] One-way integer-to-DTO money projection verified; no second financial ledger.
- [ ] Explicit quote source/READY, provenance and missing/stale behavior demonstrated.
- [ ] UNRESOLVED remains nonterminal; missing quotes never fabricate LOSS/REFUND.
- [ ] Response-delay, callback ordering, exceptions, owner lifetime and shutdown tested.
- [ ] Finite record/event budget and rejection documented; long-running retention not implied.
- [ ] Offline end-to-end example covers signal -> risk -> execution -> quotes -> result -> history -> restart.
- [ ] End-to-end recovery preserves uncertain exposure and never resubmits unknown work.
- [ ] Decide whether alpha history uses an explicit export or the separately reviewed real projection.
- [ ] Release/Debug C++17 consumer and exact-head Windows/Ubuntu CI pass.
- [ ] MinGW/MSVC compatibility checked and known baseline exclusions stated.
- [ ] Dependency commits/licenses and reproducible build instructions recorded.
- [ ] No secrets, ignored local configs, build trees or temporary datasets in release assets.
- [ ] Independent review approves alpha scope, limitations, version and release notes.
- [ ] Maintainer explicitly authorizes tag/publication after all required gates.

These are release gates, not claims that current Drafts have completed them.
The simulator can reach an offline alpha independently of a production trading
runtime. Do not postpone the first usable facade for optional fallback policies;
do not label a contract-only DTO example as a complete paper-trading platform.

## Deferred Scope

No live Polymarket, general exchange/Forex engine, live strategy, manual
settlement editor, unrestricted graph engine, independent scheduler or FX/news
provider framework. TradeRecordDB projection and compact checkpoints have
separate proposals. SimpleNamedPipe v1.1.0 is already released; do not retag it
or change its gitlink for this milestone without a concrete dependency need.
