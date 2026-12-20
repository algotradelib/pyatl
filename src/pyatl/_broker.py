"""A broker written in Python: what `trade()` asks of it, and the types its methods take and return."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date, datetime
from decimal import Decimal


class Broker:
    """A broker `trade()` trades at through its methods; `trade(..., broker=MyBroker())`.

    Subclass it, or write any class with the same members: pyatl reads them by name. Every method blocks until the
    broker answers, and raises if it cannot; amounts are `Decimal` (an `int` is taken too).

    - `connect(env)`: logs in to "demo" or "real" and returns the account's number, a non-empty `str` that stays the
      same for the account. Raise for an `env` the broker does not have.
    - `quote(symbol)`: a `Quote`.
    - `bars(symbol, interval, count)`: the latest `count` bars of an interval in `intervals`, each stamped at its open,
      as `backtest()` takes them: columns `time`, `open`, `high`, `low`, `close` and `volume`. During the session,
      `bars(symbol, "1d", 1)` is the market day's bar with its volume so far.
    - `holdings()`: a list of `Position`.
    - `instrument(symbol)`: an `Instrument`.
    - `place(order)`: sends an `Order` and returns its reference, a non-empty `str`.
    - `cancel(reference, order)`: cancels the order placed as `order` and returns None once the broker accepts it.
    - `working_orders()`: a list of `OpenOrder`, every open order of the account.
    - `order_history(start, end)`: a list of `PastOrder`, every order of the account placed from `start` to `end`
      (`datetime.date`, the market's own dates).
    - `buying_power()`: optional; what the account may spend, in the market's currency. Without it, `trade()` needs
      `cash=`.
    - `calendar(start)`: optional; a list of `TradingDay`, every market date from `start` (`datetime.date`, today in
      the market) on, a week or more. Its hours govern orders that open or increase a position; an order that only
      closes toward flat can still be sent outside them.

    A reference names one order of the account for the market day: the same `str` from `place`, in
    `working_orders`, in `order_history` and to `cancel`. A broker that numbers orders per symbol composes it, such as
    "BTCUSDT:17".

    Raise `Refused` from `place` or `cancel` only where the broker's document says the order was declined. Anything
    else they raise or return is an unknown outcome: the run holds the symbol until the order list or the history
    settles it. A list read raises, or returns every row.

    Attributes
    ----------
    name : str
        The broker and its account namespace, such as "mybroker-eu": letters, digits, "-" and "_". The run's lock
        and the journal are named after it.
    market : Market
        Where the account trades.
    intervals : tuple of str
        The intervals `bars` gives; without `calendar`, "1d" too: the run proves the market day with the daily bar.
    unique_order_references : bool
        Whether the broker never gives an order's reference to another order. False: the run cancels an order
        only on the market day it was sent.
    """

    intervals: tuple[str, ...] = ("1d",)
    unique_order_references: bool = False


@dataclass(frozen=True, kw_only=True)
class Market:
    """Where a broker's account trades, in the library's names.

    Attributes
    ----------
    country : str
        "KR" or "US".
    venue : str
        "KRX", "NXT", "COMBINED" or "unspecified"; the symbols' venue.
    currency : str
        The account's currency, such as "KRW" or "USDT".
    open, close : str
        The regular session, "HH:MM" in local time; the whole day by default.
    utc_offset : str
        The fixed offset from UTC that dates the market's day, such as "+09:00".
    """

    country: str
    venue: str
    currency: str
    open: str = "00:00"
    close: str = "24:00"
    utc_offset: str = "+00:00"


@dataclass(frozen=True, kw_only=True)
class Quote:
    """A symbol's last price.

    Attributes
    ----------
    price : Decimal
        The last traded price.
    """

    price: Decimal


@dataclass(frozen=True, kw_only=True)
class Position:
    """One holding of the account.

    Attributes
    ----------
    symbol : str
        The symbol.
    quantity : Decimal
        The quantity held.
    sellable : Decimal or None
        What may be sold now, of the whole holding; None if the broker does not say.
    price : Decimal or None
        The price the broker values it at; None if it does not say.
    """

    symbol: str
    quantity: Decimal
    sellable: Decimal | None = None
    price: Decimal | None = None


@dataclass(frozen=True, kw_only=True)
class Instrument:
    """A symbol's order rules.

    Attributes
    ----------
    ticks : tuple of (Decimal, Decimal)
        The price grid: from each price upward, its tick size, ascending; empty for no grid.
    lot_size : Decimal or None
        The quantity step, if the broker states one.
    """

    ticks: tuple[tuple[Decimal, Decimal], ...] = ()
    lot_size: Decimal | None = None


@dataclass(frozen=True, kw_only=True)
class TradingDay:
    """One market date of a broker's `calendar`; a date it leaves out is unknown, not closed.

    Attributes
    ----------
    date : datetime.date
        The market's own date.
    open : bool
        Whether the market trades that date.
    regular : tuple of (datetime, datetime) or None
        The regular session's open and close, timezone-aware, within the date; None on an open date: `market.open`
        to `market.close`.
    extended : tuple of (datetime, datetime) or None
        From the first session's start to the last's end, around `regular`; None if the broker states none.
    """

    date: date
    open: bool
    regular: tuple[datetime, datetime] | None = None
    extended: tuple[datetime, datetime] | None = None


@dataclass(frozen=True, kw_only=True)
class Order:
    """An order `place` sends.

    Attributes
    ----------
    symbol : str
        The symbol.
    side : str
        "buy" or "sell".
    type : str
        "limit" or "market".
    quantity : Decimal
        The quantity.
    limit : Decimal or None
        The limit price; None for a market order.
    time_in_force : str
        "day", "ioc", "fok" or "gtc".
    session : str
        "regular".
    """

    symbol: str
    side: str
    type: str
    quantity: Decimal
    limit: Decimal | None
    time_in_force: str
    session: str


@dataclass(frozen=True, kw_only=True)
class OpenOrder:
    """An order the broker lists as open.

    Attributes
    ----------
    reference : str
        The order's reference.
    symbol, side, type, quantity, limit, time_in_force, session
        As `Order`'s; "unknown" for a type, time in force or session that is not one of them.
    status : str
        "open", "partially_filled", "filled", "canceled", "rejected" or "unknown".
    ordered_at : datetime
        When the broker took the order, timezone-aware.
    filled : Decimal
        The quantity filled so far.
    average_price : Decimal or None
        The average fill price, in the market's currency; None before a fill.
    """

    reference: str
    symbol: str
    side: str
    type: str
    quantity: Decimal
    limit: Decimal | None
    time_in_force: str
    session: str
    status: str
    ordered_at: datetime
    filled: Decimal
    average_price: Decimal | None = None


@dataclass(frozen=True, kw_only=True)
class PastOrder(OpenOrder):
    """An order in the account's history, with `OpenOrder`'s attributes.

    Attributes
    ----------
    reference, symbol, side, type, quantity, limit, time_in_force, session, status, ordered_at, filled, average_price
        As `OpenOrder`'s.
    """


class Refused(Exception):
    """Raised by a broker's `place` or `cancel` for an order the broker declined; it does not exist.

    Parameters
    ----------
    code : str
        The broker's code for the refusal.
    message : str
        Its message.
    retry_after : float, optional
        Seconds the broker asked to wait: a refusal for its rate, and no call reaches the broker until then.
    """

    def __init__(self, code: str, message: str, retry_after: float | None = None) -> None:
        super().__init__(code, message)
        self.code = code
        self.message = message
        self.retry_after = retry_after
