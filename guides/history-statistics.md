# Trade history statistics

Include `<optionx_cpp/storages.hpp>` for the database and calculators, or
`<optionx_cpp/data/trading.hpp>` for [DTOs only](../tests/trade_history_consumer_test.cpp).
The [offline example](../examples/trade_record_db_example.cpp) uses the same
[selection](history-query.md) for a page of snapshots and the whole report.

## Weekly win rate by symbol

```cpp
optionx::TradeStatsQuery q;
q.selection.start_ms = week_start_ms;
q.selection.stop_ms = week_start_ms + 7LL * 86400000;
q.selection.time_field = optionx::TradeRecordTimeField::CLOSE_DATE;
q.selection.filter.excluded_symbols = {"BTCUSD"};
q.metrics = {optionx::TradeMetric::WINRATE};
q.group_by = {optionx::TradeStatsGroup::SYMBOL};
const auto result = db.get_stats(q);
if (!result.ok()) throw std::runtime_error(result.message);
for (const auto& entry : result.stats.by_symbol) {
    const auto& rates = entry.second;
    std::cout << entry.first << " win: " << rates.winrate
              << ", decisive win: " << rates.decisive_winrate
              << ", loss: " << rates.lossrate
              << ", draw: " << rates.standoff_rate << '\n';
}
```

The half-open window above spans seven UTC days. For local sessions compute
the two UTC bounds separately across DST transitions. To ask instead for
outcomes of orders **placed** that week, keep the same bounds and predicates:

```cpp
q.selection.time_field = optionx::TradeRecordTimeField::PLACE_DATE;
const auto placed = db.get_stats(q);
if (!placed.ok()) throw std::runtime_error(placed.message);
```

An order placed at 23:59:30 on Sunday and closed at 00:00:30 on Monday
belongs to the old week by `PLACE_DATE` and the new week by `CLOSE_DATE`.
The default `AUTO` takes the first available time in placement, send,
open, close order. It is not a close-time selection. These axes select
records; they do not move realized cash flows. A closed history is
`NOT_OPEN`; an open empty selection succeeds with zero counts. Invalid
selection, empty metrics, unknown metrics or dimensions and missing required
rates return `INVALID_ARGUMENT`. Other storage or conversion failures can
return `DB_ERROR`. Errors never publish partial statistics.

## Outcome rates

The same fractions apply to totals, BUY/SELL, every requested bucket and
meta-reports. Let `settled = wins + losses + standoffs`. Each rate is zero
when its own denominator is zero.

| Field | Formula |
| --- | --- |
| `winrate` | `wins / settled` |
| `decisive_winrate` | `wins / (wins + losses)` |
| `lossrate` | `losses / settled` |
| `standoff_rate` | `standoffs / settled` |
| `result_rate` | `(settled + refunds) / trades` |

A **standoff** (draw, ничья) is an explicit `TradeState::STANDOFF`, not
an inference from zero profit. A technical refund is `REFUND`, not a draw.
Refunds, cancellations, errors, unknown and pending states do not enter
the four binary outcome rates. `trades` counts all rows admitted by the
query, so `result_rate` still measures the share with a monetary result.

For 60 wins, 30 losses and 10 draws the win, loss and draw rates are
0.60, 0.30 and 0.10. They sum to one whenever there is a settled outcome.
The decisive win rate is 60/90. For one win, one loss, one draw and one
included open trade the win rate is 1/3 and the result rate is 3/4.

**Pre-release API change:** callers that previously used `winrate` to
exclude draws should use `decisive_winrate`. Rebuild consumers of
`TradeWinrateStats` together. The new fields are derived; trade state
values, serialization and MDBX records are unchanged.

## Request only the results you need

The default is `WINRATE` and `PROFIT` with no groupings. Counts and rates
are always available in `total`, `buy` and `sell`. Pending snapshots
and errors are excluded by default. `config.include_non_terminal` and
`config.include_errors` independently add them to counts, not money.
Included errors break outcome streaks; pending rows do not.

| Metric | Additional output and cost |
| --- | --- |
| `WINRATE` | Counts and rates only; no valuation or retained cash events. |
| `PROFIT` | Net result, volume, gross/average values, extremes, profit factor and each requested bucket's `total_profit`. |
| `SERIES` | Ordered terminal outcomes, including streaks. No valuation. |
| `EQUITY_CURVE` | Equity, cumulative P&L and, for positive baseline, its percentage. |
| `DRAWDOWN` | Absolute/relative equity drawdown and time. No chart vectors unless also requested. |
| `FREE_FUNDS` | Sweep-line funds and their drawdown. `balance_mode = SIMPLE` disables both. |
| `PROFIT_PERIODS` | Daily and hourly realized profits in the selected zone, with UTC bucket keys. |

Groups are independent, not a Cartesian product or nested full reports.
Use `SYMBOL`, `SIGNAL_NAME`, `SIGNAL_ID`, `PLATFORM_TYPE`, `ACCOUNT_TYPE`,
`ACCOUNT_ID`, `TRADE_CURRENCY`, `DURATION`, `MM_STEP` and `PING` for keyed
buckets. Empty names and zero duration do not form named or duration
buckets. Ping requires a positive value on a result. Duplicating an axis
does not double counts. Unrequested fields stay empty or default; the
absence of a requested monetary metric must not be interpreted as measured
zero profit. To get both group counts and net P&L leave the default metrics.

`HOUR`, `WEEKDAY` (Sunday = 0), `MONTH_DAY` (day 1 = 0), `MONTH` (January = 0),
`SECOND` (0..59), `MINUTE_OF_DAY` and `SECOND_OF_DAY` use the selected local
clock and require a positive timestamp. Only requested axes allocate vectors;
`by_sec` has 86,400 elements only with `SECOND_OF_DAY` or the full calculator.
Repeated wall-clock hours share a count bucket. Their realized hourly P&L
uses two distinct UTC instants. Filtering and grouping by placement never
moves cash realization to placement.

### Streak averages

Request `SERIES` for run counts and mean lengths. `WIN, LOSS, WIN, WIN`
has winning runs of lengths 1 and 2, so the mean is 1.5. A side with
no runs has mean 0.0. A standoff breaks either streak and is not a loss:
`WIN, WIN, STANDOFF, WIN, WIN, LOSS` has two winning runs of length two.
A draw with a full stake return adds zero to net profit. Refunds also
break streaks but do not count as draws.

```cpp
const double win_length = stats.series.avg_win_series;
const double loss_length = stats.series.avg_loss_series;
```

**DTO change:** `TradeSeriesStats::avg_win_series` and `avg_loss_series`
changed from `std::uint64_t` to `double`. Rebuild consumers together and
check overloads, formatting and external serializers, even where both types
have the same size. Counts and maxima remain integral. These fields are
computed, not stored in trade records; no MDBX migration is needed for them.

## Money and ordering

When `PROFIT` is requested, `profit_factor` is gross profit divided by gross
loss. Positive profit with no losses produces positive infinity. A zero
numerator with no losses produces zero. Check `std::isfinite` before JSON
export and represent an unbounded factor separately from a measured zero.

- One native currency is sufficient. With multiple currencies request counts
  only, filter to one denomination or set an explicit valuation policy.
  `config.convert_currency` takes priority, then `config.currency_matrix`
  with a base currency (direct or inverse rate), then the legacy `convert`
  callback. Use positive finite rates and finite outputs. Native records
  remain unchanged. A `TRADE_CURRENCY` breakdown does not remove the need
  to value the total. Group profits use the reporting currency.
- Use realized `profit`, not the quoted payout. Value stake at open and
  profit at close, falling back to open for a missing close. Combine all
  synthetic cash flows at one instant before computing drawdown. Release
  only a stake actually locked by a timestamped open; a close-only record
  realizes just profit. Free funds model the selected result population,
  not all live broker reservations.
- For `EQUITY_CURVE` or `DRAWDOWN`, `RECORD_BALANCE` requires one account
  key (platform, account type, account ID and native currency) across the
  contributing close snapshots. A second key, even at the same instant,
  gives `INVALID_ARGUMENT` without partial results; standalone calculators
  throw `std::invalid_argument`. Grouping by account does not split the total.
  Filter to one key or choose `PORTFOLIO_BALANCE` explicitly. This check
  does not apply to profit or win rate alone, or to `SYNTHETIC_PROFIT`.
  Both snapshot modes consume known close balances, including zero.
  Initial capital is opening
  balance or close balance minus profit. A newly observed account adds
  capital to both the portfolio baseline and its running peak, not to
  profit. Snapshot P&L and summed trade P&L can differ.
- At one close time take the last snapshot for each account by decision
  time, full trade ID and correlation ID, then sample equity once. This
  deterministic tie policy is not proof of broker event order. Streaks
  use the same tie breakers after result time. Supply stable IDs for
  in-memory data. The old `input_order` hint never bypasses ordering.

## Standalone and storage

```cpp
const auto compact = optionx::storage::TradeStatsCalculator::summarize(rows, q);
const auto full = optionx::storage::TradeStatsCalculator::calc(rows, q.config, q.selection);
const auto meta = optionx::storage::TradeMetaStatsCalculator::calc(rows, q.config, q.selection);
```

Use the full input population, not a truncated page. Standalone calculators
throw on invalid input. Full reports always request money, charts and all
time dimensions. Full meta partitions selected rows per axis and builds
a full report for each value, including all 24 hours and 7 weekdays. It
remains deliberately expensive. Normal grouped requests do not invoke it
per bucket: the same calculator updates compact buckets in one reduction.
Move `TradeStatsConfig::filter` and `time_zone` to `q.selection`. Replace
the old `TradeStatsSelection` with `selection.filter.only_first_mm_step`
or `only_last_in_group` where required. These predicates also work on lists.

The synchronous DB call reads one MDBX snapshot. Ordinary counts and profits
stream with memory proportional to requested buckets. Status projection
performs its anchor pass in the same snapshot. External converters can
re-enter the DB: the call freezes selected rows, releases the cursor and
mutex, then invokes user code. This path costs O(selected rows) extra
memory. Keep the query immutable for the duration of a call. Sorting and
chart finalization run outside the DB lock. Streaks, balances and free
funds retain relevant events; synthetic equity retains distinct timestamps.
Chronological reports can cost O(n log n) time and O(n) space. An exact
close-time selection may scan all rows. No secondary time or broker index
was added. See [measurements and API migration](api-refactor-integration.md).
