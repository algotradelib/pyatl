"""Python for algotradelib: backtests and live trading, run by its C++ engine.

A strategy is any object with `on_bar(ctx, bar)` or `on_bars(ctx, bars)`; it needs no base class:

    class Hold:
        def on_bar(self, ctx, bar):
            ctx.target(bar.symbol, 10)

    result = pyatl.backtest(Hold(), {"005930": frame}, market="kr")

`pyatl.trade` runs the same strategy through the live trading loop, on a mock broker or at a real one.
"""

import sys as _sys
from importlib.metadata import version as _version

from . import _backtest
from ._backtest import BacktestResult, Replay, backtest
from ._broker import Broker, Instrument, Market, OpenOrder, Order, PastOrder, Position, Quote, Refused, TradingDay
from ._core import ALGOTRADELIB_VERSION as algotradelib_version
from ._core import Bar, Context
from ._login import login
from ._trade import TradeResult, trade

# The module was named pyatl.backtest before; keep `from pyatl.backtest import ...` and the module path named in pickles
# made then resolving, while the package's `backtest` attribute stays the function. A result pickled before a field
# was added loads with that field's default (`BacktestResult`).
_sys.modules[__name__ + ".backtest"] = _backtest

__version__ = _version("pyatl")
__all__ = [
    "BacktestResult",
    "Bar",
    "Broker",
    "Context",
    "Instrument",
    "Market",
    "OpenOrder",
    "Order",
    "PastOrder",
    "Position",
    "Quote",
    "Refused",
    "Replay",
    "TradeResult",
    "TradingDay",
    "__version__",
    "algotradelib_version",
    "backtest",
    "login",
    "trade",
]
