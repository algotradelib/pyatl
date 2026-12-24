"""A broker written in Python, run through `trade()` on the rehearsal's fast time: an account kept in memory."""

import json
import signal
from datetime import UTC, datetime, timedelta, timezone
from decimal import Decimal
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

import pyatl

try:
    from pyatl import _brokers
except ImportError:
    _brokers = None
pytestmark = pytest.mark.skipif(_brokers is None, reason="this build or system has no _brokers")

A, B = "005930", "000660"
OPEN = datetime(2024, 1, 2, 9, tzinfo=timezone(timedelta(hours=9)))
MINUTE = timedelta(minutes=1)
START = OPEN + 5 * MINUTE


class Paper(pyatl.Broker):
    """A trades at 100 plus the minutes since the open, B at 50; a buy limit below the price rests, any other order fills.

    `fault`: "refused", "lost reply" or "empty reference" for each place, "interrupted place" for A's, "false cancel"
    or "interrupted cancel" for each cancel; "per symbol" numbers orders per symbol and rests one on B at 09:07.
    """

    name = "paper"
    market = pyatl.Market(country="KR", venue="KRX", currency="KRW", open="09:00", close="15:30", utc_offset="+09:00")
    intervals = ("1m", "1d")

    def __init__(self, fault=""):
        self.fault, self.now, self.cash, self.orders, self.held, self.calls = fault, START, Decimal(10_000), [], {}, []

    def tick(self, ns):
        self.now = datetime.fromtimestamp(ns / 1e9, OPEN.tzinfo)
        if self.fault == "per symbol" and self.now >= OPEN + 7 * MINUTE and not self.on(B):
            self.take(
                pyatl.Order(
                    symbol=B,
                    side="buy",
                    type="limit",
                    quantity=Decimal(1),
                    limit=Decimal(40),
                    time_in_force="day",
                    session="regular",
                )
            )
        for row in self.working():
            if row["side"] == "buy" and row["limit"] >= self.price(row["symbol"]):
                self.fill(row)

    def price(self, symbol):
        return Decimal(100 + (self.now - OPEN) // MINUTE if symbol == A else 50)

    def on(self, symbol):
        return [row for row in self.orders if row["symbol"] == symbol]

    def working(self):
        return [row for row in self.orders if row["status"] == "open"]

    def fill(self, row):
        price, sign = self.price(row["symbol"]), 1 if row["side"] == "buy" else -1
        self.held[row["symbol"]] = self.held.get(row["symbol"], 0) + sign * row["quantity"]
        self.cash -= sign * row["quantity"] * price
        row |= {"status": "filled", "filled": row["quantity"], "average_price": price}

    def take(self, order):
        number = len(self.on(order.symbol) if self.fault == "per symbol" else self.orders) + 1
        row = vars(order) | {"reference": str(number), "status": "open", "ordered_at": self.now, "filled": Decimal(0)}
        self.orders.append(row)
        if order.limit is None or order.side == "sell" or order.limit >= self.price(order.symbol):
            self.fill(row)
        return row["reference"]

    def connect(self, env):
        self.calls.append("connect")
        if env != "demo":
            raise ValueError(f"paper has no {env} account")
        return "" if self.fault == "no account" else "12345678"

    def quote(self, symbol):
        return pyatl.Quote(price=self.price(symbol))

    def bars(self, symbol, interval, count):
        minutes = (self.now - OPEN) // MINUTE
        if interval == "1d":
            times, closes, volumes = [OPEN.replace(hour=0)], [self.price(symbol)], [minutes]
        else:
            times = [OPEN + i * MINUTE for i in range(max(0, minutes - count), minutes)]
            closes = [100 + i if symbol == A else 50 for i in range(max(0, minutes - count), minutes)]
            volumes = [1] * len(times)
        time = np.array([t.astimezone(UTC).replace(tzinfo=None) for t in times], dtype="datetime64[ns]")
        prices = np.array(closes, dtype=float)
        return {"time": time, "open": prices, "high": prices, "low": prices, "close": prices, "volume": volumes}

    def holdings(self):
        return [pyatl.Position(symbol=s, quantity=q, sellable=q) for s, q in self.held.items() if q]

    def instrument(self, symbol):
        return pyatl.Instrument(ticks=((Decimal(0), Decimal(1)),), lot_size=Decimal(1))

    def place(self, order):
        self.calls.append("place")
        if self.fault == "refused":
            raise pyatl.Refused("40310000", "not enough cash")
        reference = self.take(order)
        if self.fault == "lost reply":
            raise ConnectionError("the reply was lost")
        if self.fault == "interrupted place" and order.symbol == A:
            raise KeyboardInterrupt
        return "" if self.fault == "empty reference" else reference

    def cancel(self, reference, order):
        self.calls.append(("cancel", reference))
        if self.fault == "false cancel":
            return False
        if self.fault == "interrupted cancel":
            raise KeyboardInterrupt
        (row,) = (row for row in self.working() if row["reference"] == reference and row["symbol"] == order.symbol)
        row["status"] = "canceled"

    def working_orders(self):
        return [pyatl.OpenOrder(**row) for row in self.working()]

    def order_history(self, start, end):
        return [pyatl.PastOrder(**row) for row in self.orders if start <= row["ordered_at"].date() <= end]


class Funded(Paper):
    def buying_power(self):
        return self.cash


class Dated(Funded):
    """Funded with a calendar of `days`, and no daily bars."""

    intervals = ("1m",)

    def __init__(self, days):
        super().__init__()
        self.days = days

    def calendar(self, start):
        self.calls.append(("calendar", start))
        return self.days

    def bars(self, symbol, interval, count):
        if interval == "1d":
            raise ValueError("no daily bars")
        return super().bars(symbol, interval, count)


class Unconfigured(Funded):
    @property
    def calendar(self):
        raise RuntimeError("calendar configuration unavailable")


class Plan:
    """Calls `steps[minute](ctx)` on A's bar of that minute since the open."""

    def __init__(self, steps):
        self.steps = steps

    def on_bar(self, ctx, bar):
        if bar.symbol == A:
            self.steps.get(int(bar.close) - 100, lambda ctx: None)(ctx)


@pytest.fixture
def run(rehearsal, monkeypatch, tmp_path):
    """Runs a plan at a broker through `trade()` from 09:05, until Ctrl-C at `minutes` past the open."""
    before = signal.signal(signal.SIGINT, signal.default_int_handler)

    def run(plan, broker, minutes=15, cash=None, interval="1m", **arguments):
        def python_broker(strategy, broker, asked):
            asked.lock_folder = str(tmp_path / "locks")
            stop = OPEN + minutes * MINUTE
            return rehearsal.python_broker(strategy, broker, asked, ns(START), ns(stop))

        module = SimpleNamespace(BrokerRun=_brokers.BrokerRun, trade_python=python_broker)
        monkeypatch.setattr(pyatl._trade, "_broker_module", lambda: module)
        return pyatl.trade(
            plan, [A, B], broker=broker, interval=interval, journal=tmp_path / "run.jsonl", cash=cash, **arguments
        )

    yield run
    signal.signal(signal.SIGINT, before)


def ns(time):
    return int(time.timestamp()) * 1_000_000_000


def answers(journal):
    """The journal's (symbol, action, outcome) for every order line but a pending one."""
    lines = [json.loads(line) for line in Path(journal).read_text().splitlines()[1:]]
    return [(e["symbol"], e["action"], e["outcome"]) for e in lines if "symbol" in e and e["outcome"] != "pending"]


@pytest.mark.parametrize(
    "kind, cash", [(Paper, "10000"), (Funded, None), (type("Undated", (Funded,), {"calendar": None}), None)]
)
def test_a_python_broker_buys_sells_and_withdraws_at_ctrl_c(run, tmp_path, kind, cash):
    broker = kind()
    plan = Plan(
        {5: lambda ctx: ctx.buy(A, 2, limit=110), 7: lambda ctx: ctx.sell(A, 1), 9: lambda ctx: ctx.buy(A, 1, limit=90)}
    )
    result = run(plan, broker, cash=cash)
    statuses = [row["status"] for row in broker.orders]
    assert (result.ending, broker.held, statuses) == ("clean", {A: 1}, ["filled", "filled", "canceled"])
    assert (A, "cancel", "accepted") in answers(tmp_path / "run.jsonl")
    assert '"scope":"paper-demo-' in (tmp_path / "run.jsonl").read_text().splitlines()[0]


TODAY, NEXT_DAY = OPEN.date(), (OPEN + timedelta(days=1), OPEN + timedelta(days=1, hours=6))


@pytest.mark.parametrize(
    "days, placed, said",
    [
        ([pyatl.TradingDay(date=TODAY, open=True)], 1, "trading at paper"),
        ([pyatl.TradingDay(date=TODAY, open=False)], 0, "market phase was never established"),
        ([pyatl.TradingDay(date=TODAY, open=True, regular=(OPEN, OPEN + 6 * MINUTE))], 0, "market phase stopped"),
        ([pyatl.TradingDay(date=TODAY, open=True, regular=NEXT_DAY)], 0, "read failed: calendar's answer: row 0"),
        (
            [
                pyatl.TradingDay(date=TODAY, open=False),
                pyatl.TradingDay(date=TODAY + timedelta(days=1), open=True, regular=(OPEN, NEXT_DAY[0])),
            ],
            0,
            "read failed: calendar's answer: row 1",
        ),
    ],
)
def test_a_python_broker_with_a_calendar_buys_only_in_the_hours_it_states(run, capsys, days, placed, said):
    broker = Dated(days)
    run(Plan({10: lambda ctx: ctx.buy(A, 1)}), broker)
    err = capsys.readouterr().err
    assert (broker.calls.count("place"), ("calendar", TODAY) in broker.calls) == (placed, True)
    assert said in err and ("market phase" in err) == ("market phase" in said)


def test_a_refused_place_is_counted_as_refused(run, tmp_path):
    result = run(Plan({5: lambda ctx: ctx.buy(A, 1)}), Funded("refused"))
    assert (result.refused, answers(tmp_path / "run.jsonl")) == (1, [(A, "place", "rejected")])


@pytest.mark.parametrize("fault", ["lost reply", "empty reference"])
def test_a_place_of_unknown_outcome_holds_the_symbol_until_the_history_settles_it(run, tmp_path, fault):
    """A target of 1 on every bar: the market order filled at once, and the broker never lists it."""
    broker = Funded(fault)
    result = run(Plan({minute: lambda ctx: ctx.target(A, 1) for minute in range(5, 15)}), broker)
    assert (result.ending, broker.calls.count("place"), broker.held) == ("clean", 1, {A: 1})
    assert answers(tmp_path / "run.jsonl")[:2] == [(A, "place", "indeterminate"), (A, "place", "resolved")]


@pytest.mark.parametrize("fault", ["false cancel", "interrupted cancel"])
def test_a_cancel_of_unknown_outcome_leaves_the_run_unclean(run, tmp_path, fault):
    broker = Funded(fault)
    with pytest.raises(RuntimeError, match=f"did not end cleanly.*resting: buy 1 {A}"):
        run(Plan({5: lambda ctx: ctx.buy(A, 1, limit=90)}), broker)
    assert (A, "cancel", "indeterminate") in answers(tmp_path / "run.jsonl")
    assert [row["status"] for row in broker.orders] == ["open"]


def test_ctrl_c_in_a_place_stops_the_run_and_withdraws_its_other_order(run, tmp_path):
    later = []
    plan = Plan({5: lambda ctx: ctx.buy(B, 1, limit=40), 7: lambda ctx: ctx.buy(A, 1), 9: later.append})
    broker = Funded("interrupted place")
    result = run(plan, broker)
    assert (result.ending, later, [row["status"] for row in broker.orders]) == ("clean", [], ["canceled", "filled"])
    journal = answers(tmp_path / "run.jsonl")
    assert (A, "place", "indeterminate") in journal and (B, "cancel", "accepted") in journal


def test_an_order_on_another_symbol_under_the_same_number_is_not_cancelled(run):
    """The run's order on A is number 1, filled; B's own number 1 rests from 09:07, and the run takes it for its own."""
    broker = Funded("per symbol")
    with pytest.raises(RuntimeError, match=f"did not end cleanly.*resting: buy 1 {B}"):
        run(Plan({5: lambda ctx: ctx.buy(A, 1)}), broker)
    assert [call for call in broker.calls if call != "place"] == ["connect"]


@pytest.mark.parametrize(
    "broker, env, error, message, calls",
    [
        (lambda: NO_CANCEL(), None, TypeError, "no method cancel", []),
        (lambda: type("Minutes", (Paper,), {"intervals": ("1m",)})(), None, ValueError, "intervals has no '1d'", []),
        (lambda: Funded(), "real", ValueError, "paper has no real account", ["connect"]),
        (lambda: Funded("no account"), None, ValueError, "account's number, a non-empty str", ["connect"]),
        (lambda: Unconfigured(), None, RuntimeError, "calendar configuration unavailable", []),
    ],
)
def test_a_broker_is_refused_before_any_order(run, broker, env, error, message, calls):
    made = broker()
    with pytest.raises(error, match=message):
        run(Plan({}), made, env=env)
    assert made.calls == calls


def test_bars_a_run_does_not_trade_are_refused_before_the_login(run):
    broker = type("Seconds", (Paper,), {"intervals": ("1s", "1d")})()
    with pytest.raises(ValueError, match="interval '1s': a run trades bars of 1m to 4h and 1d"):
        run(Plan({}), broker, interval="1s")
    assert broker.calls == []


NO_CANCEL = type(
    "NoCancel",
    (pyatl.Broker,),
    {k: v for k, v in vars(Paper).items() if k not in ("cancel", "__dict__", "__weakref__")},
)
