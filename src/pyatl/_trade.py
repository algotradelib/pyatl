"""`trade()`: a Python strategy through algotradelib's live trading loop, on a mock broker or at a real one."""

from __future__ import annotations

import os
import threading
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from decimal import Decimal
from typing import Any

from ._backtest import _decimal, _series, _settings
from ._broker import Broker


@dataclass(frozen=True)
class TradeResult:
    """What one run left.

    `fills` and `orders` are dicts of columns. Times are ns since the epoch (UTC), on the mock market's clock.

    Attributes
    ----------
    ending : str
        How the run ended: "clean", every order of the run's filled or withdrawn. Any other ending raises.
    fills : dict of str to array, or None
        One row per fill: `time`, `symbol`, `side` ("buy" or "sell"), `order_id`, `quantity`, `price` (slippage
        included), `commission` and `tax`. None at a broker.
    orders : dict of str to array, or None
        One row per order the mock broker accepted: `time`, `symbol`, `side`, `order_id`, `quantity` and `status`
        ("filled" or "canceled"). None at a broker.
    refused : int
        How many orders were refused by the run's checks or the broker, such as a buy above the cash left, or a target
        `limit_offset` could not price. An order asked for again at the next bar counts again.
    cash : float or None
        The account's cash at the end. At a broker, with `cash=`, the run's cash as last booked; else None.
    positions : dict of str to float, or None
        Shares held at the end, by symbol; a symbol not held is left out. None at a broker.
    open_orders : list of dict
        At a broker, the orders not the run's own resting on its symbols at the end, which it left: `symbol`, `side`,
        `order_id`, `quantity` and `limit`.
    journal : str
        The path of the run's journal.
    currency : str
        The run's currency, its market's; empty where it is not known.
    """

    ending: str
    fills: dict[str, Any] | None
    orders: dict[str, Any] | None
    refused: int
    cash: float | None
    positions: dict[str, float] | None
    open_orders: list[dict[str, Any]]
    journal: str
    currency: str = ""


def trade(
    strategy: Any,
    data: Mapping[str, Any] | Sequence[str],
    *,
    journal: str | os.PathLike[str],
    broker: str | Broker = "mock",
    env: str | None = None,
    warmup: int = 0,
    interval: str = "1d",
    stamp: str | None = None,
    cash: int | str | Decimal | None = None,
    commission: float | str | Decimal | None = None,
    min_commission: int | str | Decimal | None = None,
    sell_tax: float | str | Decimal | None = None,
    slippage_ticks: int | None = None,
    scale: int | None = None,
    limit_offset: float | str | Decimal | None = None,
    max_order_value: float | str | Decimal | None = None,
    max_position: float | str | Decimal | None = None,
    max_gross_exposure: float | str | Decimal | None = None,
    max_orders_per_minute: int | None = None,
    market: str | None = None,
    price_rule: str | None = None,
) -> TradeResult:
    """Runs `strategy` through the live trading loop, on a mock broker or at a real one.

    On the mock no real order is sent: the market moves through `data` in 15-minute steps without waiting. When the
    data ends, open orders are withdrawn and positions are kept.

    **At a broker this places orders.** It runs until Ctrl-C, then withdraws its open orders and returns once the
    broker shows them gone. The guide's page on brokers says what each one adds.

    Parameters
    ----------
    strategy : object
        As for `backtest()`. Its targets and orders are sent once the handler has returned. `ctx.cash()` is what may
        still be spent, and None in `on_start`; at a broker that states no buying power, None on every bar.
    data : mapping of str to frame, or list of str
        On the mock, symbol to daily bars, as `backtest()` takes them. At a broker, the symbols.
    journal : str or path
        The file the run writes its orders to. On the mock, one that holds an earlier run's orders is refused. At a
        broker, give the same file again after a stop or a crash; it belongs to one broker, environment, key and
        account, so settle what it still waits for before changing the key.
    broker : str or Broker
        "mock", or one of the library's brokers, such as "kis" or "upbit". `pyatl.login()` stores a broker's login.
        Without one, the broker's environment variables are read, such as `UPBIT_API_KEY` and `UPBIT_SECRET_KEY`.
        Or a broker written in Python, such as `MyBroker()` (`Broker`).
    env : str
        At a broker, "demo", the default where it has one, or "real" to trade real money, which is always written
        out. A broker written in Python is given "demo", the default, or "real".
    warmup : int
        How many periods the strategy is shown first, as history: its targets and orders on them are not sent.
    interval : str
        "1d" on the mock. At a broker, one it gives bars for, from "1m" to "4h" or "1d".
    stamp, slippage_ticks, scale, market, price_rule
        As for `backtest()`; the mock only.
    cash, commission, min_commission, sell_tax
        As for `backtest()` on the mock. At a broker that states no buying power `cash` is required: what a new run may
        spend, its fees from the other three. A journal that holds a run goes on with that run's own balance.
    limit_offset : float, str or Decimal
        Sends a target as a limit this far from its symbol's last close: 0.01 is 1 % above it for a buy and 1 % below
        for a sell, on the price grid on the safe side. At least 0 and below 0.3. A target equal to the position is sent
        without a price, and one without a close yet is refused. None: a market order.
    max_order_value, max_position, max_gross_exposure : float, str or Decimal
        Limits at a broker: an order's value, a symbol's quantity, and the value of everything held and on order. An
        order over one is refused, not made smaller. A market order is valued at the last price and may fill above it.
    max_orders_per_minute : int
        A limit at a broker.

    Returns
    -------
    TradeResult
        The mock's orders, fills, cash and positions at the end; at a broker, the others' orders left on the symbols.

    Raises
    ------
    RuntimeError
        If the run did not end cleanly, such as an order of the run's not shown gone, which the message names, or at a
        broker if an order rests on one of the symbols at the start.

    Notes
    -----
    If a handler raises, or on Ctrl-C, the run's open orders are withdrawn and no handler is called again, `on_stop`
    included; the exception is raised, but at a broker Ctrl-C is the normal stop and the result is returned. Python
    delivers Ctrl-C to the main thread only.

    An order refused by the run's checks or the broker, such as a buy above the cash left, is counted in `refused`. So
    is a target, `buy` or `sell` in `on_stop` when the mock's data ends: the run is already stopping, and it is not
    sent.

    One order per symbol is sent until it is accounted for. A target waits for that; a `buy` or `sell` is dropped, as is
    one in `on_start`, and is not counted in `refused`. `target(symbol, 0)` sells the whole holding, fractions included.

    At a broker:

    - Only a bar that ends after the start may trade; ask for orders in a bar handler, not in `on_start`.
    - Any order resting on the symbols refuses the start, one of an earlier run too: cancel it by hand.
      The run may cancel only the orders the broker acknowledged to it: for the run's life where the broker never
      gives an order's number to another, else only one both sent and acknowledged on the market day it is
      cancelled on; one it may no longer cancel makes the stop raise. Another's order is never cancelled: it, and an
      order whose cancel was refused or failed, keeps the run from placing on that symbol while the broker lists it.
    - The run sees only listed orders, so its symbols are its alone: no order by hand, by cmdatl or in an app on them
      meanwhile. One pyatl run of a user trades at a broker and environment on a computer at a time.
    - With `cash=`, an order shown "accepted" may still need booking on the same journal, even when no order is open.
    """
    mock_only = {"stamp": stamp, "slippage_ticks": slippage_ticks, "scale": scale}
    mock_only |= {"market": market, "price_rule": price_rule}
    limits = {
        "max_order_value": max_order_value,
        "max_position": max_position,
        "max_gross_exposure": max_gross_exposure,
    }
    broker_only = {"env": env, **limits, "max_orders_per_minute": max_orders_per_minute}
    for name, value in (broker_only if broker == "mock" else mock_only).items():
        if value is not None:
            raise ValueError(f"{name} is not for broker={broker!r}")
    path = os.fspath(journal)
    exact = {"limit_offset": limit_offset, "cash": cash, "commission": commission}
    exact |= {"min_commission": min_commission, "sell_tax": sell_tax, **limits}
    exact = {name: None if value is None else _decimal(value) for name, value in exact.items()}
    if broker != "mock":
        if threading.current_thread() is not threading.main_thread():
            raise RuntimeError("a run at a broker starts in the main thread, where Python delivers Ctrl-C")
        brokers = _broker_module()
        asked = brokers.BrokerRun()
        asked.amounts = {name: value for name, value in exact.items() if value is not None}
        asked.env, asked.interval, asked.journal = env, interval, path
        asked.symbols, asked.warmup, asked.max_orders_per_minute = _symbols(data), warmup, max_orders_per_minute
        if not isinstance(broker, str):
            return TradeResult(**brokers.trade_python(strategy, broker, asked), journal=path)
        asked.broker = broker
        return TradeResult(**brokers.trade(strategy, asked), journal=path)
    if interval != "1d":
        raise ValueError(f"interval {interval!r} is not supported on the mock; it takes daily bars ('1d')")
    if not data:
        raise ValueError("no series given")
    from . import _live  # not at the top: a backtest does not need it

    stamp, scale = stamp or "open", 4 if scale is None else scale
    series = [_series(symbol, frame, interval, stamp, scale) for symbol, frame in data.items()]
    costs = (value or 0 for value in (commission, min_commission, sell_tax, slippage_ticks))
    settings = _settings("us" if market is None else market, price_rule, cash, *costs)
    return TradeResult(**_live.trade(strategy, series, settings, warmup, path, exact["limit_offset"]), journal=path)


def _symbols(data: Any) -> list[str]:
    if isinstance(data, (str, Mapping)) or not all(isinstance(symbol, str) for symbol in data):
        raise TypeError("at a broker, data is a list of symbols")
    if not data or len(set(data)) != len(data):
        raise ValueError("at a broker, data is at least one symbol, each given once")
    return list(data)


def _broker_module() -> Any:
    try:
        from . import _brokers  # not at the top: only a run at a broker needs OpenSSL
    except ImportError as error:
        raise ImportError("trading at a broker needs OpenSSL's libraries, which could not be loaded") from error
    return _brokers
