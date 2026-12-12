# pyatl <img src="docs/logo.png" align="right" height="139" alt="" />

<!-- badges: start -->
[![conda-check](https://github.com/algotradelib/pyatl/actions/workflows/conda-check.yaml/badge.svg?branch=main)](https://github.com/algotradelib/pyatl/actions/workflows/conda-check.yaml?query=branch%3Amain)
[![pip-check](https://github.com/algotradelib/pyatl/actions/workflows/pip-check.yaml/badge.svg?branch=main)](https://github.com/algotradelib/pyatl/actions/workflows/pip-check.yaml?query=branch%3Amain)
[![wheel-check](https://github.com/algotradelib/pyatl/actions/workflows/wheel-check.yaml/badge.svg?branch=main)](https://github.com/algotradelib/pyatl/actions/workflows/wheel-check.yaml?query=branch%3Amain)
[![codecov](https://codecov.io/gh/algotradelib/pyatl/graph/badge.svg)](https://codecov.io/gh/algotradelib/pyatl)
[![Python Versions](https://img.shields.io/badge/python-3.12%20%7C%203.13%20%7C%203.14%20%7C%203.15-blue)](https://github.com/algotradelib/pyatl/blob/main/pyproject.toml)
<!-- badges: end -->

Python strategies on [algotradelib](https://github.com/algotradelib/algotradelib)'s C++ backtest.
You write the strategy in Python; the replay, the fills and the costs run in C++.

```python
import pandas as pd
import pyatl


class Hold:
    def on_bar(self, ctx, bar):
        ctx.target(bar.symbol, 10)  # hold 10 shares, bought at the next bar's open


frame = pd.read_csv("bars.csv", parse_dates=["time"])
result = pyatl.backtest(Hold(), {"005930": frame}, commission=0.00015, sell_tax=0.002)
print(result.closing_equity, result.total_return, result.max_drawdown)
```

Documentation: <https://algotradelib.github.io/python/>.

How pyatl's Python API and its C++ extension use algotradelib's modules:

![pyatl and algotradelib](docs/architecture.png)

## Install

pyatl needs Python 3.12 or newer and an installed algotradelib; see [its install guide](https://github.com/algotradelib/algotradelib#install).
Then:

```sh
pip install git+https://github.com/algotradelib/pyatl.git
```

If algotradelib is installed under a prefix CMake does not search, set `CMAKE_PREFIX_PATH` to that prefix.
`pyatl.algotradelib_version` tells which library version a build was made against.
NumPy is its only Python dependency; the examples read data with pandas, installed separately (`pip install pandas`).

## Writing a strategy

A strategy is any object with these methods; it needs no base class.

| Method | Called |
| --- | --- |
| `on_start(ctx)` | once, before the first bar (optional) |
| `on_bar(ctx, bar)` | for each bar, in time order |
| `on_bars(ctx, bars)` | once per period, with every symbol's bar for it (instead of `on_bar`) |
| `on_stop(ctx)` | after the last bar (optional) |

- `bar`: `symbol`, `time` (the period end, ns since the epoch, UTC), `open`, `high`, `low`, `close`, `volume`.
- `ctx`: `now`, `target(symbol, quantity)`, `buy(symbol, quantity)`, `sell(symbol, quantity)`, `position(symbol)`, `cash()`.

Both are valid only during the call; keep the numbers, not the objects.

`backtest()` takes a dict of symbol to bars: a pandas or polars DataFrame, or a dict of arrays.
The time is a `time` column or a pandas `DatetimeIndex`, as datetime64; integer times are refused.
[`examples/sma_crossover.py`](examples/sma_crossover.py) is a complete strategy.

`target` states how many shares to hold; `buy` and `sell` each submit one order, good for the day:

```python
ctx.buy("005930", 5)  # a market order for 5 shares
ctx.sell("005930", 5)
ctx.buy("005930", 5, limit=9900)  # a limit order
```

A limit is put on the tick grid on the safe side: a buy down, a sell up.
One within floating-point error of a whole won, such as `1000 * 1.005`, counts as that won first.
Every call is one more order, and `position` does not change until it fills, so a limit order that waits is sent again if the next bar asks for it.
One handler call takes either a target or orders for a symbol, not both.

Market orders, a target's included, fill at the next bar's open.
`fill="decision-close"` fills them at the symbol's last close when the order was decided instead, the convention of backtests that trade on the close.
It is optimistic: a real order cannot trade at a close already seen.
`fill="next-close"` fills them at the next bar's close instead; it prices daily or shorter bars, and an order that would fill on a weekly or longer bar halts the replay.

## Feeding a replay yourself

`backtest()` replays the bars you give it in time order.
When the sequence is yours to define (rolling windows, a resampled path, bars generated as the run goes), feed a `Replay` in as many steps as you like, then finish it once:

```python
replay = pyatl.Replay(Hold(), ["005930"], commission=0.00015)
for part in parts:  # each a {symbol: bars} dict, as backtest() takes
    replay.feed(part)
result = replay.finish()
```

For a sequence you build as one long table, `feed_bars(symbol, time, open=..., high=..., low=..., close=..., volume=...)` replays its rows in the order given.
Each feed is checked before any of it runs: a symbol's bars must move forward in time, and no bar may end before the bar fed before it.
The bars still run through the C++ engine one at a time; in our measurements, feeding in blocks took no longer than one `backtest()` call over the same bars.

## A mock run

`trade()` runs the same strategy through algotradelib's live trading loop, with its order checks and its journal.
It is a mock run: the broker is an in-memory market made from your daily bars, and no real order is sent.

```python
result = pyatl.trade(Hold(), {"005930": frame}, journal="run.jsonl", commission=0.00015, sell_tax=0.002)
print(result.ending, result.cash, result.positions)
```

The market moves through the bars without waiting, and the run ends with the data: open orders are withdrawn and positions are kept.
Each run needs a new journal file.
If a handler raises, or you press Ctrl-C, the open orders are withdrawn, no handler is called again, and the exception is raised.
Python delivers Ctrl-C to the main thread only, so a run on another thread does not see it.
`ctx.cash()` is what may still be spent: cash less what open buys reserve, and `None` in `on_start`.
The run sends one order per symbol until that one is accounted for: a target waits, and a `buy` or `sell` is dropped, as is one in `on_start`.
For two `buy` calls on one symbol, a backtest can work both orders, and this run sends at most one.

## The result

`BacktestResult` holds the fills (with commission, sale tax and slippage), the equity curve, the library's summary (total return, Sharpe, Sortino, maximum drawdown, turnover, costs paid), and what did not go as asked: refused orders with the library's reason, orders left unfilled, gaps, bars whose equity could not be valued, and the lowest cash if it went below zero.
It also carries the library's cautions that hold for every replay (volumes ignored, the bars' venue unknown, every held share sellable, buying power as the replay's own cash, with buys not capped at it), and `multiple_instruments` when more than one symbol traded.
The fills and the equity curve are columns (NumPy arrays, and lists for the symbol, side, order id and tag), so any other measure is a few lines of NumPy or pandas away.

## Status

Early.
It backtests Korean (KRX) stocks in whole shares.
A position below zero needs `shorts=True`; no borrow is modelled.
`trade()` runs on a mock broker only.
Other markets, stop orders, cancelling an order and trading at a real broker are not supported yet.

## Acknowledgements

This project was developed with the assistance of generative AI tools.

## Disclaimer

pyatl is released under the MIT license; see [LICENSE](LICENSE).
The software is provided as is, without warranty of any kind, and the authors are not liable for any loss, including trading losses, arising from its use.
Nothing in this repository is investment advice.
