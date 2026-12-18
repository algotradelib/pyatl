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

`pyatl.trade()` runs the same strategy through algotradelib's live trading loop, on a mock broker or at a real one.

![pyatl and algotradelib](docs/architecture.png)

## Documentation

- [Get started](https://algotradelib.github.io/python/get_started.html): a first backtest, its result and a mock run.
- [Reference](https://algotradelib.github.io/python/reference/): every function and class.
- [`examples/sma_crossover.py`](examples/sma_crossover.py): a complete strategy.
- [`examples/paper_broker.py`](examples/paper_broker.py): a complete broker written in Python, a paper account that runs as is.

## Install

pyatl needs Python 3.12 or newer and [algotradelib](https://github.com/algotradelib/algotradelib#install).

```sh
pip install git+https://github.com/algotradelib/pyatl.git
```

## Status

Early: it backtests Korean (KRX) stocks in whole shares; trading at a broker, one of the library's or one written in Python, is new and runs on Linux and macOS.

## Acknowledgements

This project was developed with the assistance of generative AI tools.

## Disclaimer

pyatl is released under the MIT license; see [LICENSE](LICENSE).
The software is provided as is, without warranty of any kind, and the authors are not liable for any loss, including trading losses, arising from its use.
Nothing in this repository is investment advice.
