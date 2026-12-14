# Recovery Baseline Measurements

Local experiment, 2026-12-14. Windows x64, Intel Xeon E5-2696 v3 (18 cores,
36 logical processors), MinGW GCC 15.2.0, CMake Release (`-O3 -DNDEBUG`),
C++17. One sample per component in a fresh process, OS cache not flushed.
Build/test activity also ran on the machine. These are diagnostic baseline
measurements, not statistical performance guarantees or independent Linux/MSVC
Release measurements. Debug smoke is a correctness check, not this benchmark.

## Workload

1k/10k/100k completed physical operations and validated logical completions,
all in one native USD risk scope, plus two fixed PREPARED operation chains in
two account/scope namespaces and one native EUR settlement awaiting valuation.
The two PREPARED chains are discovery sentinels, not a fully admitted live
execution fixture with reservations. There are N terminal reservations and
no active reservation tokens; scope-isolated unknown exposure is exercised by
the separate SyntheticHost regression tests.

Each completed operation has four operation revisions, one physical settlement
and one logical completion (6N+2 journal rows). Preparation uses normal
validated settlement/completion UOWs, in batches of 256. Independent one-step
series/MM owners avoid quadratic fixture preparation. A separate synthetic
hot checkpoint contains all N receipts/intent keys to isolate the existing
growing serializer/hydration cost. This is not a claim that N live transitions
were progressed through one series. Outbox registration precedes only the last
completion, yielding a fixed two-envelope physical/group page referencing that
hot checkpoint. Fixture preparation is excluded from recovery latency.

The canonical algorithms are unchanged; their storage open and admission audit
remain enabled. The empty opt-in index table adds only a constant legacy check.
Index migration occurs **after** the baseline modes. Shadow startup additionally
performs the new complete recovery-index audit. Faster indexed discovery does
not replace readiness, reservation/owner hydration or any full audit.

## Timing

Milliseconds, excluding startup from individual component latency. Startup
column uses the fresh `recover` process before migration.

| Component | 1k | 10k | 100k |
| --- | ---: | ---: | ---: |
| Storage open + startup audit | 241.49 | 2104.14 | 21341.44 |
| Explicit admission audit | 198.78 | 2049.04 | 20908.23 |
| Canonical operation discovery | 104.14 | 1099.63 | 10722.21 |
| `durable_readiness()` | 274.90 | 9469.06 | Censored: process timeout 300 s |
| Reservation load + RiskAdmission hydration | 18.79 | 160.40 | 1666.06 |
| Hot series + MM read/hydration | 13.12 | 127.81 | 1377.10 |
| Canonical pending valuation discovery | 14.86 | 146.46 | 1361.39 |
| Two-envelope outbox validation | 11.59 | 113.14 | 1179.39 |
| Explicit recovery-index migration | 775.55 | 8082.32 | 78493.96 |
| Storage open with both full audits | 405.26 | 4025.88 | 39627.89 |
| One-item shadow outstanding page | 0.230 | 0.225 | 0.219 |

`durable_readiness()` performs N*(N+2) completion/operation comparisons:
1,002,000; 100,020,000; 10,000,200,000 respectively. No attempt is made to hide
this nested loop with a smaller historical fixture or to call discovery timing
the total recovery time. The runner's timeout covers the **whole process**,
including startup; a censored timeout is not a measured component latency.

## Records And Serialized Bytes

These are actual fixture table inventories, measured outside the timed region.
For unchanged bulk readers, they also give the exact rows/value bytes returned
by that bulk table load. They do not measure key bytes, MDBX tree pages, cache
misses, OS disk traffic, or every auxiliary point read in audits/outbox.

| Table | Rows 1k / 10k / 100k | Value bytes 1k / 10k / 100k |
| --- | --- | --- |
| Journal | 6002 / 60002 / 600002 | 2473695 / 25167750 / 256067805 |
| Reservations | 1000 / 10000 / 100000 | 368572 / 3725576 / 37655580 |
| Settlements | 1001 / 10001 / 100001 | 278856 / 2825864 / 28655872 |
| All series | 1000 / 10000 / 100000 | 766426 / 7795433 / 79255440 |
| All MM records | 1000 / 10000 / 100000 | 157786 / 1597788 / 16177790 |

Discovery loads the whole journal once, not only its matching operation rows.
Readiness loads it twice plus the reservation table; its quadratic comparisons
are in-memory, not billions of DB reads. Risk hydration loads all reservations;
pending valuation discovery loads all settlements and queries the sole missing
valuation. Admission audit visits at least the journal/reservation inventories,
then performs additional group/roster/evidence/index lookups. Its aggregate
point-read bytes and all outbox auxiliary bytes are **not instrumented** here;
the inventories are not presented as total I/O counts for those paths.

The shadow page counters instrument actual returned value bytes and point/range
calls (including repeated metadata/head reads). All three sizes visit one
range row, three index points, one canonical point and one sequence point;
they read 1028, 1051 and 1074 value bytes respectively. No historical journal scan
occurs inside the timed page. Fixed row count, not constant serialized identity
length, is the intended bound.

## Memory And Interpretation

Canonical recover process peak working set: 25,235,456 bytes (1k),
178,647,040 (10k), 1,740,947,456 (100k). This is the process high-water mark,
including startup audit, allocator retention and memory mapping, not isolated
incremental memory for `recover()`. Shadow startup/process memory must not be
omitted when discussing an apparently small discovery page. Shadow process peak
working set is 28,667,904; 212,267,008; 2,078,056,448 bytes respectively. Its
100k startup costs 39.63 seconds, versus 21.34 seconds for legacy canonical open.

Existing storage/owner copying and validation remain history-dependent.
Index storage retains O(N) heads and completions, plus outstanding references;
this is not retention/compaction. Normal index hooks touch one operation or
one group's members, not every completed operation. Full rebuild/audit remains
history-sized memory/time. Separate checkpoint/dedup review is necessary before
claiming a bounded production bootstrap or settlement cost.

## Reproduction And Evidence

```powershell
cmake -S . -B .build/recovery-release -G "MinGW Makefiles" `
  -DCMAKE_BUILD_TYPE=Release -DOPTIONX_BUILD_RECOVERY_BENCHMARK=ON `
  -DOPTIONX_BUILD_DEPS=OFF -DOPTIONX_DEPS_BUILD_DIR=<matching-prefix>
cmake --build .build/recovery-release --target trading_system_recovery_benchmark
./tools/run-recovery-benchmark.ps1 `
  -Executable .build/recovery-release/trading_system_recovery_benchmark.exe `
  -OutputDirectory .tmp/recovery-benchmark
```

The configured compiler/make binary must match the dependency prefix. Local raw
JSONL/stdout/stderr evidence is retained under `.tmp/7eb-benchmark/release`;
the compact [machine-readable measurements](benchmarks/recovery-baseline-2026-12-14.json)
are committed for review. These were collected from a development build; its
executable SHA-256 is recorded, not presented as an independently built CI artifact.
generated MDBX fixtures/builds are ignored and are not committed. The runner
refuses overwriting evidence, resumes only completed mode records, uses fresh
processes and labels censored timeouts. CI uses count 3 only, as an executable
smoke check; it does not independently reproduce these Release measurements.
