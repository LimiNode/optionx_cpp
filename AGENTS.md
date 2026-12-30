# AGENTS.md

Этот файл намеренно короткий. Это индекс для AI coding agents, которые
работают в `optionx_cpp`; открывай только те документы, которые нужны для
текущей задачи.

## Read First

- [Coding agent workflow](guides/coding-agent-workflow.md) - базовый процесс для
  задач с изменением файлов.
- [Project overview](guides/project-overview.md) - назначение библиотеки,
  публичная поверхность, основные домены и поток выполнения.
- [Trading system architecture](guides/TRADING_SYSTEM_ARCHITECTURE.md) -
  границы нового домена торговых систем, identity model и adapter boundary.
- [Trading system reuse audit](guides/TRADING_SYSTEM_REUSE_AUDIT.md) -
  инвентаризация существующих DTO, платформ, Router и storage перед runtime.
- [Trading system contracts](guides/TRADING_SYSTEM_CONTRACTS.md) - предложенные
  минимальные lifecycle, context, branching и risk contracts.
- [Trading system implementation plan](guides/TRADING_SYSTEM_IMPLEMENTATION_PLAN.md) -
  последовательность небольших PR и первый synthetic vertical slice.
- [Durable delivery and recovery proposal](guides/trading-system-batch7e.md) -
  7E-0 audit, outbox review gate and bounded recovery index plan.
- [Trading system 7E-A](guides/trading-system-batch7e-a.md) - transactional
  history outbox, bounded delivery, target receipt and ACK/crash contract.
- [SimulatorPlatform contract](guides/simulator-platform-contract.md) -
  SIM-0: независимая paper-trading платформа, правила, котировки и инварианты.
- [Offline simulator core](guides/simulator-core.md) - SIM-2: bounded manual-clock
  ledger, immutable policy snapshots, fixtures, result queries and examples.
- [Simulator market data](guides/simulator-market-data.md) - SIM-3: scoped Router
  binding, owner receive time, strict as-of quotes and unresolved exposure.
- [Simulator multi-source contract](guides/simulator-market-data-multisource.md) -
  SIM-3C source priority, fallback, provenance, expiry evidence and offline runtime limits.
- [Simulator API boundary](guides/simulator-api-contract.md) - SIM-4A identity
  and native-money DTO mapping.
- [Manual SimulatorPlatform](guides/simulator-platform.md) - SIM-4B owner
  checkpoints, Router replay, account reads and bounded offline execution.
- [Platform API guide](guides/platform-api-guide.md) - практический справочник
  по платформам, модулям, событиям, DTO, storage и bridge API.
- [API and header contracts](guides/api-and-header-contracts.md) - публичный
  API, include-модель, typed broker results, trade result/history contracts.
- [Market data router guide](guides/market-data-router.md) - канонический
  контракт Router, provider registry, replay, ownership и bot-thread dispatch.
- [Market data router guide RU](guides/market-data-router.ru.md) - русский
  перевод, обновляемый вместе с каноническим руководством.
- [Lifecycle stack guide](guides/lifecycle-stack.md) - канонический контракт
  общего process/shutdown API и staged reverse-order shutdown.
- [Lifecycle stack guide RU](guides/lifecycle-stack.ru.md) - русский перевод,
  обновляемый вместе с каноническим руководством.
- [Codebase orientation](guides/codebase-orientation.md) - карта проекта,
  DDD-слои, зависимости, расширение и безопасные точки входа.
- [Build and test](guides/build-and-test.md) - CMake options, зависимости,
  локальные проверки, примеры и generated output.
- [Implementation notes](guides/implementation-notes.md) - lifecycle, pub-sub,
  task scheduling, HTTP/WebSocket, trade queue, session DB и ограничения.
- [Trading system Batch 2](guides/trading-system-batch2.md) - pure filters,
  decision snapshots and fixed-point sizing policies.
- [Trading system Batch 5A](guides/trading-system-batch5a.md) - architecture
  gate for durable identity, MDBX ownership and recovery; no runtime yet.
- [Trading system Batch 3](guides/trading-system-batch3.md) - single-owner series
  transitions, settlement idempotency and fixed-roster split aggregation.
- [Trade check API research](guides/trade-check2-research.md) - границы
  доказанного контракта `trade_check2.php` и решение не использовать его как
  authoritative tick-history API.
- [Bridge lifecycle guide](guides/bridge-lifecycle-guide.md) - reusable
  lifecycle, callback, shutdown, thread-joining and transport-race patterns for
  bridge implementations and reviews.
- [TradingView bridge research](guides/tradingview-bridge-research.md) -
  найденные пути TradingView -> bridge, webhook constraints, browser-extension
  MVP и риски.
- [Bridge protocol v1 draft](guides/bridge-protocol-v1.md) -
  общий draft протокола для HTTP/WebSocket/named-pipe мостов.
- [Bridge Protocol v1 runtime quickstart](guides/protocol-v1-bridge-runtime.md) -
  практическое подключение HTTP/WebSocket и named-pipe runtime-мостов.
- [Bridge examples map](guides/bridge-examples.md) - карта runnable examples,
  public includes и config types для каждого bridge family.
- [Bridge protocol v1 draft RU](guides/bridge-protocol-v1.ru.md) -
  русский перевод draft протокола; английская версия каноническая, RU
  синхронизируется с EN и не является источником обратных правок.
- [Bridge taxonomy](guides/bridge-taxonomy.md) - как раскладывать bridge family
  и transport ownership, включая protocol_v1, legacy named pipe, TradingView и
  BotBinary.
- [Telegram bridge design](guides/telegram-bridge-design.md) - план будущего
  Telegram sidecar/stdio bridge, history export, parser и auth/proxy boundary.
- [Coding style](guides/coding-style.md) - naming, namespace, Doxygen,
  обработка ошибок, ownership и header-only правила.
- [Git workflow](guides/git-workflow.md) - branch policy, PR-only workflow,
  branch naming и проверки перед PR.
- [Commit conventions](guides/commit-conventions.md) - формат коммитов, если
  пользователь просит создать commit.

## Header Ownership And Include Context

Before editing a header under `include/optionx_cpp`, classify it as a
supported public entry point or an internal leaf:

- Supported public entry points are the aggregate/facade headers listed in
  `guides/api-and-header-contracts.md`. Headers under paths such as
  `platforms/<Platform>/`, `market_data/`, and `data/*` are internal leaves
  unless the documentation explicitly promotes them.
- An internal leaf is not a standalone include target. Do not add a project
  cross-domain include, a `../` path, or a broad aggregate merely to make the
  leaf compile in isolation. A leaf may use standard-library, third-party,
  and same-family dependencies supplied by its owning domain.
- The nearest owning aggregate/facade owns the complete cross-domain include
  closure and its order. Add prerequisites there, before including the leaf.
  For example, `platforms.hpp` prepares `utils.hpp`, `data.hpp`,
  `components.hpp`, and the platform contracts before including
  `platforms/IntradeBarPlatform.hpp`; that context transitively supplies
  `platforms/IntradeBarPlatform/ObservedTickHistory.hpp`.
- Tests and examples that verify the include contract must include the same
  supported aggregate used by consumers. Do not use a direct leaf include as
  an aggregate/include-policy test. A direct leaf test is valid only when the
  leaf is intentionally documented and tested as self-contained.
- When the ownership is unclear, inspect the owning aggregate and its include
  order first, then verify the chosen public path with an aggregate consumer
  compile before changing a leaf include.

## Critical Defaults

- Keep task worktrees in `.worktrees/`, builds and prebuilt dependencies in
  `.build/`, scratch files and reports in `.tmp/`, and download caches in
  `.cache/`, relative to the primary checkout. Do not create sibling task
  directories outside the project. See [Git workflow](guides/git-workflow.md#local-workspace-layout).
- For live Intrade Bar authorization smoke tests, use the ignored local config
  file `tests/intrade_bar_api/intrade_bar_api.local.env` for credentials and
  proxy settings. The file is not auto-discovered: select it explicitly with
  `OPTIONX_INTRADE_BAR_CONFIG_FILE`; explicitly supplied environment variables
  override values from the file. The canonical launch instructions are in
  `tests/intrade_bar_api/CLI.md`. Never print or commit passwords, proxy
  credentials, cookies, session IDs, or auth tokens.
- Перед правками проверь `git status --short` и не перетирай чужие изменения.
- Не коммить напрямую в `main`; создай отдельную ветку и PR, если пользователь
  явно не попросил прямой commit в `main`.
- `TradeUpPlatform` — legacy/retired unsupported integration, сохранённая для
  исторической справки. Она не входит в поддерживаемую platform surface; не
  исправляй и не расширяй её, пока поддержка явно не будет возобновлена.
- Для поиска по репозиторию используй `rg` / `rg --files`.
- Держи библиотеку header-only, если задача явно не требует нового `.cpp`.
- Для публичных data/module/platform domains используй ближайший aggregate
  include point вместо ручного восстановления порядка зависимостей в leaf headers.
- Для bridge families используй только `include/optionx_cpp/bridges.hpp` или
  umbrella headers `bridges/metatrader_file.hpp`, `bridges/named_pipe.hpp`,
  `bridges/trading_view.hpp`; leaf/detail bridge headers не являются
  самостоятельными include-точками.
- Внутри одной header family используй реальный путь относительно включающего
  файла, например `"telegram/TelegramRawMessage.hpp"` из umbrella в `bridges/`
  или `"detail/Parser.hpp"` из соседнего family header.
- Cross-domain dependencies из вложенных headers подключай через установленный
  префикс, например `<optionx_cpp/data/trading.hpp>`. Не используй
  `"optionx_cpp/..."` и не полагайся на `include/optionx_cpp` как include-root.
- Для project-owned C/C++ headers используй `#pragma once` и non-reserved
  include guard без leading underscore, например
  `OPTIONX_HEADER_<PATH>_<FILE>_<EXT>_INCLUDED`.
- Проект ориентирован на C++17 и CMake `>= 3.18`.
- Переиспользуй `utils::EventBus`, `utils::EventMediator`, `utils::TaskManager`
  и `Base*Module` вместо локальных аналогов pub-sub, loop и task queue.
- Не меняй account/trade/session state напрямую, если для этого уже есть event,
  manager или provider.
- В async/HTTP/WebSocket коде сохраняй lifecycle: `run()` -> periodic
  `process()` -> `shutdown()`/drain/cancel.
- Platform-owned HTTP requests and `RequestManager` state are owner-loop
  confined: create/configure requests from the platform `TaskManager` loop.
  External threads must use `BaseTradingPlatform::post_task()` or an
  equivalent enqueue API; do not add direct cross-thread `RequestManager` or
  `HttpClient` calls without an explicit synchronization and lifecycle contract.
- CPU-heavy work such as site-login proof-of-work must have both a bounded
  attempt budget and a `std::chrono::steady_clock` deadline. Admit at most the
  explicitly supported number of concurrent operations, reject excess work
  before queueing, and release admission state on success, failure, cancel,
  timeout, scheduler rejection, and shutdown.
- В recursive async/HTTP callbacks проверяй ownership graph. `lambda` или
  `std::function` не должна через `std::shared_ptr` владеть объектом, который
  содержит эту же callback-функцию: это создаёт постоянный reference cycle.
  Для self-reference храни `std::weak_ptr`, а strong ownership удерживай
  только на время конкретной in-flight операции. Проверь освобождение на
  success, failure, cancel и timeout и добавь regression/lifetime test.
- `raw this` в delayed/in-flight callback допустим только при явно доказанном
  owner lifecycle: shutdown должен cancel/drain/join такие callbacks до
  уничтожения owner либо callback должен иметь stable lifetime guard. Наличие
  другого `std::shared_ptr` в callback само по себе не продлевает lifetime
  объекта, на который указывает `raw this`.
- Для публичных headers сохраняй Doxygen `///` с `\file`, `\class`, `\brief`.
- Для code changes запускай самые узкие релевантные tests/examples; для
  documentation-only изменений достаточно Markdown/link smoke-check.
- Для bridge protocol draft основная версия - английская
  `guides/bridge-protocol-v1.md`; при изменении её синхронизируй русский
  перевод `guides/bridge-protocol-v1.ru.md`. Не вноси смысловые изменения в
  английский документ, исходя только из русской версии.
- Для market-data Router каноническая версия - английская
  `guides/market-data-router.md`. Любое смысловое изменение синхронизируй с
  `guides/market-data-router.ru.md` в том же PR; русский перевод не является
  источником обратных изменений английского контракта.
- Для общего lifecycle stack каноническая версия - английская
  `guides/lifecycle-stack.md`. Любое смысловое изменение синхронизируй с
  `guides/lifecycle-stack.ru.md` в том же PR; русский перевод не является
  источником обратных изменений английского контракта.
