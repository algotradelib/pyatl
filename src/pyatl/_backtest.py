"""`Replay` and `backtest()`: a Python strategy over bar data, replayed by algotradelib in C++."""

from __future__ import annotations

import math
import numbers
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from decimal import Decimal
from typing import Any

import numpy as np

from . import _core


@dataclass(frozen=True)
class BacktestResult:
    """What one replay produced.

    `fills`, `equity`, `rejected` and `refused` are dicts of columns (`pandas.DataFrame(result.fills)` makes
    a table). Times are ns since the epoch (UTC). `halted` says why the replay stopped early, if it did; the
    figures then cover only what ran. Figures are NaN where the library has none. A result saved before a field
    existed loads with that field's default: None for a count or flag it did not report, True for the four constant
    cautions (they held for every replay), NaN for `periods_per_year`, "KRW" for `currency`; it keeps the
    `annualized_sharpe` it saved.

    Attributes
    ----------
    bars : int
        Bars replayed.
    fills : dict of str to array
        One row per fill: `time`, `symbol`, `side` ("buy" or "sell"), `order_id` (the id the replay gave the
        order that filled; each replay numbers its own), `tag` (the order's tag, "pyatl"), `quantity`, `price`
        (slippage included), `commission`, `tax` (sale tax) and `slippage` (the price per share given up to
        slippage, already in `price`).
    equity : dict of str to array
        The equity curve: `time`, `equity`, and `period_return`, the library's return since the previous point
        (rounded to eight places), the series its Sharpe and Sortino are computed from. A return is NaN on the
        first point, after an unvalued bar, after a point with equity at or below zero, and where the exact
        arithmetic fails; if equity was at or below zero before the last point, the library reports no Sharpe
        or Sortino at all.
    opening_equity, closing_equity : str
        Equity at the first and last point, as exact decimal text; empty when the curve has no point.
    halted : str or None
        Why the replay stopped early, or None.
    total_return, max_drawdown : float
        The return over the run and the largest fall from a peak, as fractions (0.05 is 5 %).
    sharpe, sortino : float
        Per period of the equity curve (one bar's interval), not annualized.
    annualized_sharpe : float
        `sharpe` times the square root of `periods_per_year`, a rule that assumes serially uncorrelated returns;
        NaN when there is no count. `sharpe`, per period, is reported either way.
    turnover : float
        Everything traded (buys and sells, quantity x price) divided by the opening equity, over the whole run.
    commission_paid, tax_paid, slippage_paid : float
        Costs over the run; NaN where the library cannot state a total.
    rejected : dict of str to list
        Targets the runner could not turn into an order: `symbol` and `reason` (the library's name).
    refused : dict of str to list or array
        Orders the risk guard refused: `symbol` and `reason` (lists; the reason is the library's name), and, as
        arrays, the `limit` exceeded and
        the value `attempted`, in the reason's own unit (shares for `quantity_not_sellable`), NaN where the
        reason has none.
    unfilled : int
        Orders still waiting when the replay ended.
    gaps : int
        Bars that did not follow the bar before them; nothing is interpolated across a gap.
    unvalued_bars : int
        Bars at which the equity could not be valued exactly (a total too large for an exact decimal); such
        a bar has no point in `equity`. The library's own figures leave the next period's return out; a
        return computed between two exported points would span the missing bar. Check it is 0 before
        computing measures from `equity` per period.
    lowest_cash : float
        The lowest cash an execution left, if an execution took cash below zero; NaN otherwise, which
        includes a run that started below zero and executed nothing. Short sale proceeds count as cash, so
        leverage through shorts does not show here (see `shorts`).
    aborted : int
        Orders cleared when the replay halted, apart from `unfilled`.
    overdrawn_bars : int
        Input bars that ended with cash below zero (with several symbols, one per symbol's bar); short sale
        proceeds count as cash, as for `lowest_cash`.
    unchecked_fill_causality : int
        Decisions to fill an order against a bar that the engine could not check were made before that bar
        (for example with weekly, monthly or yearly bars stamped at their close). Counted when the order is
        matched to the bar, before it is priced, so it is not a count of fills.
    market_price_rule : str
        The configured market-price rule: "decision-close" or "next-close" when the replay was made with that
        `fill`, empty under the default (the next bar's open).
    market_fills_by_rule : int
        Fills that rule priced; 0 under the default.
    expired_day_orders : int or None
        Orders withdrawn unfilled when their trading session ended, as a day order expires live: for example a
        "decision-close" order whose symbol had no price yet and whose next daily bar has no open.
    multiple_instruments : bool or None
        Whether more than one symbol executed: the library's caution about survivorship bias. A universe chosen
        from today's listings leaves out names delisted during the period, which flatters the result; the library
        cannot see how the symbols were chosen, so a hand-picked list sets it too.
    cost_totals_incomplete : bool or None
        Whether some cost could not be summed exactly (amounts far beyond any real account, such as a huge
        `min_commission`); `commission_paid`, `tax_paid` and `slippage_paid` are then NaN.
    volume_ignored : bool
        Always True: fills are never capped by traded volume, and queue position, market impact and borrowing are
        not modelled, so a result says nothing about how much capital the strategy can take.
    bar_tape_unverified : bool
        Always True: bars carry no venue, so the replay cannot know which tape (KRX, NXT or consolidated) they
        came from, and a live run's bars can differ.
    sellable_is_whole_holding : bool
        Always True: every share held counts as sellable; live, a broker can report fewer (unsettled, pledged or
        locked shares) and refuse a sale the replay allowed.
    buying_power_is_ledger_cash : bool
        Always True: the replay's buying power is its own cash, with no settlement modelled, while a broker
        computes buying power on its own terms. pyatl does not cap buys at that cash either: a buy may take cash
        below zero, which `overdrawn_bars` and `lowest_cash` report.
    periods_per_year : float
        The periods in a year that `annualized_sharpe` uses: the `periods_per_year` argument if given, otherwise
        counted from this replay's own equity curve, as its points less one over the years between its first and
        last point (365.25 days each). A given count is reported as given, even on an empty replay; a counted one
        is NaN with fewer than two points at distinct times. Annualizing needs this number known: a replay shorter
        than a year extrapolates its own rate, with no full cycle of nights, weekends and holidays, so its
        annualized figure can be inflated (against 245 KRX sessions a year of 390 1m bars each, about 1.22 times
        for a week of daily bars and about 2.35 times for one day of 1m bars); give `periods_per_year` to set it.
        A counted rate is that of intervals between points, not of the returns that enter `sharpe`: the point
        after an unvalued bar carries no return, and a stretch of unvalued bars lowers the count.
    currency : str
        The currency of every amount, the market's.
    """

    bars: int
    fills: dict[str, Any]
    equity: dict[str, Any]
    opening_equity: str
    closing_equity: str
    halted: str | None
    total_return: float
    sharpe: float
    annualized_sharpe: float
    max_drawdown: float
    sortino: float
    turnover: float
    commission_paid: float
    tax_paid: float
    slippage_paid: float
    rejected: dict[str, Any]
    refused: dict[str, Any]
    unfilled: int
    gaps: int
    unvalued_bars: int
    lowest_cash: float
    aborted: int
    overdrawn_bars: int
    unchecked_fill_causality: int
    market_price_rule: str
    market_fills_by_rule: int
    # Fields added after the first release default, so older callers and saved results still load: unknown counts
    # and flags as None, the constants as the True they always were, the count as NaN, the currency as KRW.
    expired_day_orders: int | None = None
    multiple_instruments: bool | None = None
    cost_totals_incomplete: bool | None = None
    volume_ignored: bool = True
    bar_tape_unverified: bool = True
    sellable_is_whole_holding: bool = True
    buying_power_is_ledger_cash: bool = True
    periods_per_year: float = math.nan
    currency: str = "KRW"


class Replay:
    """One backtest that you feed yourself, in as many steps as you like, then finish once.

    `backtest()` is a `Replay` fed once. Use a `Replay` when the sequence of bars is yours to define: a
    resampled path, a rolling window, bars generated as the run goes. The bars still run through the C++
    engine one at a time; in our measurements, feeding a sequence in blocks took no longer than one
    `backtest()` call over the same bars.

    Parameters
    ----------
    strategy : object
        An object with `on_bar(ctx, bar)` or `on_bars(ctx, bars)` (not both), and optionally `on_start(ctx)`,
        called once before the first bar, and `on_stop(ctx)`. A target set at a bar's close fills at the next
        bar's open (see `fill`); one set in `on_start`, where `ctx.now` is 0, at the first bar's open.
    symbols : sequence of str
        Every symbol the replay may receive. Their order breaks ties between bars of the same period.
    interval : str
        The bars' interval, a count and a unit as the library names it, such as "1m", "5m", "1h", "1d", "1w"
        or "1mo".
    stamp : str
        "open" if a bar's time is its period's start, "close" if its end.
    cash : int, str or Decimal, optional
        Starting cash. None: 100,000, or 100,000,000 on a market in KRW.
    commission : float, str or Decimal
        Commission rate on every fill (0.00015 is 0.015 %).
    min_commission : int, str or Decimal
        Minimum commission per fill.
    sell_tax : float, str or Decimal
        Securities transaction tax rate on sales.
    slippage_ticks : int
        Price ticks against the order on each fill; they do nothing where the market has none (see `price_rule`).
    scale : int
        Decimal places kept when prices and volumes are converted to exact decimals.
    shorts : bool
        Whether a sale may sell shares not held. Off by default: such a sale is refused whole as
        `quantity_not_sellable`, so a long position targeted below zero is not closed either. On, the sale fills
        like any other (taxed by `sell_tax`, its proceeds added to cash) and the position is valued at each bar's
        close; no borrow, fee, margin or recall is modelled. Since the proceeds count as cash, `ctx.cash()`
        includes them, and leverage through shorts does not show in `lowest_cash` or `overdrawn_bars`.
    fill : str
        The price a market order fills at, on the next eligible bar of that symbol, stamped at its period end.
        "next-open" (the default) is that bar's open. "decision-close" is the symbol's last observed close when
        the order was decided, before slippage: the convention of backtests that trade on the close. It is
        optimistic, since a real order cannot trade at a close already seen. After a gap in the symbol's data
        that close can be days old; with no close seen yet, the order fills at the next bar's open. "next-close"
        is that bar's close: the price basis of backtests that fill on the next bar's close, a price convention,
        not a simulation of a closing order, and a bar stamped at its close is taken at that instant. It prices
        bars of a day or less: an order that would fill on a weekly or longer bar halts the replay, with the
        reason in `halted`; receiving such bars alone does not.
        `market_price_rule` and `market_fills_by_rule` in the result name the rule and count its fills.
    periods_per_year : float, optional
        The periods in a year that `annualized_sharpe` uses. None (the default) counts them from the equity
        curve; see `BacktestResult.periods_per_year`. Must be finite and above 0.
    market : str
        The market of every symbol: "us" (USD, the default), "kr" (KRX stocks in KRW), "crypto" (KRW) or "crypto-usdt"
        (USDT). It decides the currency, the trading session, the default cash and the prices an order may have:
        KRX's ticks on "kr", any price on the others. Quantities are whole numbers on each.
    price_rule : str, optional
        "us-equity" puts "us" on the US equity grid: $0.01 from $1, $0.0001 below. Limits are rounded onto it, and
        `slippage_ticks` steps on it. None: the market's own.

    Attributes
    ----------
    symbols : tuple of str
        The symbols the replay may receive, in the order that breaks ties.

    Notes
    -----
    Every feed is checked whole before its first bar reaches the engine: each symbol's bars must come later
    than its previous one, and no bar may end before the bar fed before it. A refused feed raises
    `ValueError` and changes nothing. An exception raised by the strategy ends the replay: later calls raise
    `RuntimeError`. A strategy handler may not feed or finish its own replay.
    """

    def __init__(
        self,
        strategy: Any,
        symbols: Sequence[str],
        *,
        interval: str = "1d",
        stamp: str = "open",
        cash: int | str | Decimal | None = None,
        commission: float | str | Decimal = 0,
        min_commission: int | str | Decimal = 0,
        sell_tax: float | str | Decimal = 0,
        slippage_ticks: int = 0,
        scale: int = 4,
        shorts: bool = False,
        fill: str = "next-open",
        periods_per_year: float | None = None,
        market: str = "us",
        price_rule: str | None = None,
    ) -> None:
        symbols = list(symbols)
        for symbol in symbols:
            if not isinstance(symbol, str):
                raise TypeError(f"a symbol is a str (keeping leading zeros, '005930'), not {type(symbol).__name__}")
        settings = _settings(market, price_rule, cash, commission, min_commission, sell_tax, slippage_ticks)
        settings.shorts = shorts
        settings.fill = fill
        if periods_per_year is not None:
            # A bool is an int to Python and would pass as 1 or 0; the finite-and-above-0 check is the C++ side's.
            if isinstance(periods_per_year, bool) or not isinstance(periods_per_year, numbers.Real):
                raise TypeError(f"periods_per_year is a number or None, not {type(periods_per_year).__name__}")
            settings.periods_per_year = float(periods_per_year)
        self._interval, self._stamp, self._scale = interval, stamp, scale
        self._core = _core.Replay(strategy, symbols, settings, interval, stamp)
        self._index = {symbol: i for i, symbol in enumerate(symbols)}

    @property
    def symbols(self) -> tuple[str, ...]:
        """The symbols the replay may receive, in the order that breaks ties."""
        return tuple(self._core.symbols)

    def feed(self, data: Mapping[str, Any]) -> None:
        """Feeds whole series, one per symbol, merged by time.

        Parameters
        ----------
        data : mapping of str to frame
            Symbol to bars, as `backtest()` takes them: a pandas or polars DataFrame, or a mapping of arrays,
            with `open` (optional), `high`, `low`, `close`, `volume`, and the time as a `time` column or a
            pandas DatetimeIndex. A symbol's rows may come in any order; two rows for the same period are
            refused.
        """
        series = [_series(symbol, frame, self._interval, self._stamp, self._scale) for symbol, frame in data.items()]
        self._core.feed_series(series)

    def feed_bars(
        self,
        symbol: Any,
        time: Any,
        *,
        high: Any,
        low: Any,
        close: Any,
        volume: Any,
        open: Any = None,
    ) -> None:
        """Feeds bars in the order given: the sequence you define.

        Parameters
        ----------
        symbol : array of int or str
            Each bar's symbol: an index into `symbols`, or the symbol itself.
        time : array of datetime64
            Each bar's time; naive is read as UTC, integers are refused.
        high, low, close, volume : array of float
            Each bar's prices and volume.
        open : array of float, optional
            Each bar's open; omitted or NaN where the source has none.
        """
        time_ns = _time_ns(time)
        n = len(time_ns)
        open_ = np.full(n, np.nan) if open is None else _array(open)
        self._core.feed_bars(
            self._codes(symbol, n),
            time_ns,
            open_,
            _array(high),
            _array(low),
            _array(close),
            _array(volume),
            self._scale,
        )

    def finish(self) -> BacktestResult:
        """Ends the replay: calls `on_stop`, fills nothing further, and returns the result."""
        return BacktestResult(**self._core.finish())

    def _codes(self, symbol: Any, n: int) -> np.ndarray:
        array = np.asarray(symbol)
        if array.ndim != 1 or len(array) != n:
            raise ValueError("symbol must be a one-dimensional array with as many rows as time")
        if array.dtype.kind in "iu":
            return np.ascontiguousarray(array, dtype=np.int64)
        if array.dtype.kind in "UOT":  # T: NumPy 2's StringDType
            labels, inverse = np.unique(array, return_inverse=True)
            try:
                codes = np.array([self._index[label] for label in labels.tolist()], dtype=np.int64)
            except KeyError as error:
                raise ValueError(f"unknown symbol: {error.args[0]!r}") from None
            except TypeError:
                raise TypeError("symbol labels must be str") from None
            return np.ascontiguousarray(codes[inverse.reshape(-1)])
        raise TypeError(f"symbol is an array of int (indices into symbols) or of str, not {array.dtype}")


def backtest(
    strategy: Any,
    data: Mapping[str, Any],
    *,
    interval: str = "1d",
    stamp: str = "open",
    cash: int | str | Decimal | None = None,
    commission: float | str | Decimal = 0,
    min_commission: int | str | Decimal = 0,
    sell_tax: float | str | Decimal = 0,
    slippage_ticks: int = 0,
    scale: int = 4,
    shorts: bool = False,
    fill: str = "next-open",
    periods_per_year: float | None = None,
    market: str = "us",
    price_rule: str | None = None,
) -> BacktestResult:
    """Replays `data` through `strategy` and returns the result.

    Parameters
    ----------
    strategy : object
        An object with `on_bar(ctx, bar)` or `on_bars(ctx, bars)` (not both), and optionally `on_start(ctx)`,
        called once before the first bar, and `on_stop(ctx)`. A target set at a bar's close fills at the next
        bar's open (see `fill`); one set in `on_start`, where `ctx.now` is 0, at the first bar's open.
    data : mapping of str to frame
        Symbol to bars. Each value is a pandas or polars DataFrame, or a mapping of arrays, with `open`
        (optional), `high`, `low`, `close`, `volume`, and the time as a `time` column or a pandas
        DatetimeIndex. The time must be datetime64 (naive is read as UTC); integers are refused rather than
        guessed (`pd.to_datetime(df.ts, unit="s")`).
    interval : str
        The bars' interval, a count and a unit as the library names it, such as "1m", "5m", "1h", "1d", "1w"
        or "1mo".
    stamp : str
        "open" if a bar's time is its period's start, "close" if its end.
    cash : int, str or Decimal, optional
        Starting cash. None: 100,000, or 100,000,000 on a market in KRW.
    commission : float, str or Decimal
        Commission rate on every fill (0.00015 is 0.015 %).
    min_commission : int, str or Decimal
        Minimum commission per fill.
    sell_tax : float, str or Decimal
        Securities transaction tax rate on sales.
    slippage_ticks : int
        Price ticks against the order on each fill; they do nothing where the market has none (see `price_rule`).
    scale : int
        Decimal places kept when prices and volumes are converted to exact decimals.
    shorts : bool
        Whether a sale may sell shares not held. Off by default: such a sale is refused whole as
        `quantity_not_sellable`, so a long position targeted below zero is not closed either. On, the sale fills
        like any other (taxed by `sell_tax`, its proceeds added to cash) and the position is valued at each bar's
        close; no borrow, fee, margin or recall is modelled. Since the proceeds count as cash, `ctx.cash()`
        includes them, and leverage through shorts does not show in `lowest_cash` or `overdrawn_bars`.
    fill : str
        The price a market order fills at, on the next eligible bar of that symbol, stamped at its period end.
        "next-open" (the default) is that bar's open. "decision-close" is the symbol's last observed close when
        the order was decided, before slippage: the convention of backtests that trade on the close. It is
        optimistic, since a real order cannot trade at a close already seen. After a gap in the symbol's data
        that close can be days old; with no close seen yet, the order fills at the next bar's open. "next-close"
        is that bar's close: the price basis of backtests that fill on the next bar's close, a price convention,
        not a simulation of a closing order, and a bar stamped at its close is taken at that instant. It prices
        bars of a day or less: an order that would fill on a weekly or longer bar halts the replay, with the
        reason in `halted`; receiving such bars alone does not.
        `market_price_rule` and `market_fills_by_rule` in the result name the rule and count its fills.
    periods_per_year : float, optional
        The periods in a year that `annualized_sharpe` uses. None (the default) counts them from the equity
        curve; see `BacktestResult.periods_per_year`. Must be finite and above 0.
    market : str
        The market of every symbol: "us" (USD, the default), "kr" (KRX stocks in KRW), "crypto" (KRW) or "crypto-usdt"
        (USDT). It decides the currency, the trading session, the default cash and the prices an order may have:
        KRX's ticks on "kr", any price on the others. Quantities are whole numbers on each.
    price_rule : str, optional
        "us-equity" puts "us" on the US equity grid: $0.01 from $1, $0.0001 below. Limits are rounded onto it, and
        `slippage_ticks` steps on it. None: the market's own.

    Returns
    -------
    BacktestResult
        The fills, the equity curve and the summary figures.
    """
    if not data:
        raise ValueError("no series given")
    replay = Replay(
        strategy,
        list(data),
        interval=interval,
        stamp=stamp,
        cash=cash,
        commission=commission,
        min_commission=min_commission,
        sell_tax=sell_tax,
        slippage_ticks=slippage_ticks,
        scale=scale,
        shorts=shorts,
        fill=fill,
        periods_per_year=periods_per_year,
        market=market,
        price_rule=price_rule,
    )
    replay.feed(data)
    return replay.finish()


def _settings(
    market: str,
    price_rule: str | None,
    cash: Any,
    commission: Any,
    min_commission: Any,
    sell_tax: Any,
    slippage_ticks: int,
) -> _core.Settings:
    settings = _core.Settings()
    settings.market, settings.price_rule = market, price_rule
    settings.cash = None if cash is None else _decimal(cash)
    settings.commission = _decimal(commission)
    settings.min_commission = _decimal(min_commission)
    settings.sell_tax = _decimal(sell_tax)
    settings.slippage_ticks = slippage_ticks
    return settings


def _decimal(value: Any) -> str:
    """Exact decimal text; a float goes through its shortest repr (0.00015, not 0.000149999...)."""
    if isinstance(value, float):
        value = Decimal(repr(value))
    if isinstance(value, Decimal):
        return format(value, "f")
    return str(value)


def _array(values: Any) -> np.ndarray:
    return np.ascontiguousarray(np.asarray(values, dtype=np.float64))


def _column(frame: Any, name: str) -> np.ndarray:
    return _array(frame[name])


def _has(frame: Any, name: str) -> bool:
    try:
        return name in frame
    except TypeError:
        return False


def _time_ns(values: Any) -> np.ndarray:
    tz = getattr(getattr(values, "dtype", None), "tz", None)
    if tz is not None:  # pandas, timezone-aware: to UTC, then naive
        if hasattr(values, "tz_convert"):
            values = values.tz_convert("UTC").tz_localize(None)
        else:
            values = values.dt.tz_convert("UTC").dt.tz_localize(None)
    array = np.asarray(values)
    if array.dtype.kind != "M":
        raise TypeError(
            f"the time must be datetime64, not {array.dtype}; convert it first, e.g. pd.to_datetime(df.ts, unit='s')"
        )
    return np.ascontiguousarray(array.astype("datetime64[ns]").view(np.int64))


def _series(symbol: str, frame: Any, interval: str, stamp: str, scale: int) -> _core.Series:
    time = frame["time"] if _has(frame, "time") else getattr(frame, "index", None)
    if time is None:
        raise ValueError(f"{symbol}: no 'time' column and no DatetimeIndex")
    time_ns = _time_ns(time)
    open_ = _column(frame, "open") if _has(frame, "open") else np.full(len(time_ns), np.nan)
    return _core.make_series(
        symbol,
        time_ns,
        open_,
        _column(frame, "high"),
        _column(frame, "low"),
        _column(frame, "close"),
        _column(frame, "volume"),
        interval,
        stamp,
        scale,
    )
