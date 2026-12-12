"""`trade()`: a Python strategy through algotradelib's live trading loop, on a mock broker."""

from __future__ import annotations

import os
from collections.abc import Mapping
from dataclasses import dataclass
from decimal import Decimal
from typing import Any

from ._backtest import _series, _settings


@dataclass(frozen=True)
class TradeResult:
    """What one mock run left.

    `fills` and `orders` are dicts of columns. Times are ns since the epoch (UTC), on the mock market's clock.

    Attributes
    ----------
    ending : str
        How the run ended: "clean", every order filled or withdrawn. Any other ending raises.
    fills : dict of str to array
        One row per fill: `time`, `symbol`, `side` ("buy" or "sell"), `order_id`, `quantity`, `price` (slippage
        included), `commission` and `tax` (KRW).
    orders : dict of str to array
        One row per order the mock broker accepted: `time`, `symbol`, `side`, `order_id`, `quantity` and `status`
        ("filled" or "canceled").
    refused : int
        How many orders were refused by the run's checks or the mock broker, such as a buy above the cash left.
        An order asked for again at the next bar counts again.
    cash : float
        The account's cash at the end, KRW.
    positions : dict of str to float
        Shares held at the end, by symbol; a symbol not held is left out.
    journal : str
        The path of the run's journal.
    """

    ending: str
    fills: dict[str, Any]
    orders: dict[str, Any]
    refused: int
    cash: float
    positions: dict[str, float]
    journal: str


def trade(
    strategy: Any,
    data: Mapping[str, Any],
    *,
    journal: str | os.PathLike[str],
    broker: str = "mock",
    warmup: int = 0,
    interval: str = "1d",
    stamp: str = "open",
    cash: int | str | Decimal = 100_000_000,
    commission: float | str | Decimal = 0,
    min_commission: int | str | Decimal = 0,
    sell_tax: float | str | Decimal = 0,
    slippage_ticks: int = 0,
    scale: int = 4,
) -> TradeResult:
    """Runs `strategy` through the live trading loop on a mock broker; no real order is sent.

    The mock market moves through `data` in 15-minute steps without waiting. When the data ends, open orders are
    withdrawn and positions are kept.

    Parameters
    ----------
    strategy : object
        As for `backtest()`. Its targets and orders are sent once the handler has returned. `ctx.cash()` is what may
        still be spent (cash less what open buys reserve), and None in `on_start`.
    data : mapping of str to frame
        Symbol to daily bars, as `backtest()` takes them.
    journal : str or path
        The file the run writes its orders to; one that holds an earlier run's orders is refused.
    broker : str
        "mock", the only broker supported yet.
    warmup : int
        How many periods the strategy is shown first, as history: its targets and orders on them are not sent.
    interval : str
        "1d", the only interval supported yet.
    stamp, cash, commission, min_commission, sell_tax, slippage_ticks, scale
        As for `backtest()`.

    Returns
    -------
    TradeResult
        The fills, the orders, and the cash and positions at the end.

    Raises
    ------
    RuntimeError
        If the run did not end cleanly.

    Notes
    -----
    If a handler raises, or on Ctrl-C, open orders are withdrawn, no handler is called again and the exception is
    raised. Python delivers Ctrl-C to the main thread only.

    An order refused by the run's checks or the mock broker, such as a buy above the cash left, is counted in
    `refused` and not listed in `orders`. So is a target, `buy` or `sell` in `on_stop`: the run is already stopping, and
    it is not sent.

    One order per symbol is sent until it is accounted for. A target waits for that; a `buy` or `sell` is dropped, as is
    one in `on_start`, and is not counted in `refused`.
    """
    if broker != "mock":
        raise ValueError(f"broker {broker!r} is not supported yet; only 'mock' is")
    if interval != "1d":
        raise ValueError(f"interval {interval!r} is not supported yet; trade() takes daily bars ('1d')")
    if not data:
        raise ValueError("no series given")
    from . import _live  # not at the top: it may need a shared Boost.JSON, which a backtest does not

    path = os.fspath(journal)
    series = [_series(symbol, frame, interval, stamp, scale) for symbol, frame in data.items()]
    settings = _settings(cash, commission, min_commission, sell_tax, slippage_ticks)
    return TradeResult(**_live.trade(strategy, series, settings, warmup, path), journal=path)
