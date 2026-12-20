"""A broker written in Python: a paper account in memory, on a market open all day, priced by a random walk.

    python examples/paper_broker.py

It trades two symbols each minute until Ctrl-C, then prints the run's end and the account.
Every method of `pyatl.Broker` is written out.
A broker around its own SDK keeps their shape and calls the SDK where this one reads its own lists.
"""

import random
import tempfile
from datetime import UTC, datetime, timedelta
from decimal import Decimal
from pathlib import Path

import numpy as np

import pyatl

MINUTES_A_DAY = 1440


class Walk:
    """One symbol's minute bars from `origin`: each close a random step from the last, kept as time passes."""

    def __init__(self, symbol, price=10_000):
        self.random = random.Random(symbol)
        self.opens, self.closes, self.volumes = [], [], []
        self.day_open, self.day_high, self.day_low, self.day_volume = [], [], [], []
        self.price = price

    def extend(self, minute):
        while len(self.closes) <= minute:
            i, open_ = len(self.closes), self.price
            self.price = max(1, round(open_ * (1 + self.random.gauss(0, 0.001))))
            volume = self.random.randint(1, 100)
            self.opens.append(open_)
            self.closes.append(self.price)
            self.volumes.append(volume)
            high, low = max(open_, self.price), min(open_, self.price)
            if i % MINUTES_A_DAY == 0:
                self.day_open.append(open_)
                self.day_high.append(high)
                self.day_low.append(low)
                self.day_volume.append(volume)
            else:
                self.day_open.append(self.day_open[-1])
                self.day_high.append(max(self.day_high[-1], high))
                self.day_low.append(min(self.day_low[-1], low))
                self.day_volume.append(self.day_volume[-1] + volume)


class PaperBroker(pyatl.Broker):
    """A paper account: orders fill against the walk's price when a read or an order comes after it crosses them."""

    name = "paper"
    market = pyatl.Market(country="KR", venue="unspecified", currency="KRW")
    intervals = ("1m", "1d")

    def __init__(self, cash=1_000_000):
        self.cash, self.held, self.orders, self.walks = Decimal(cash), {}, [], {}
        self.origin = (self.now() - timedelta(days=1)).replace(hour=0, minute=0, second=0, microsecond=0)

    def now(self):
        return datetime.now(UTC)

    def minute(self):
        return (self.now() - self.origin) // timedelta(minutes=1)

    def walk(self, symbol):
        """The symbol's walk and the minute it reaches now, read once: the clock moves between two reads."""
        walk, now = self.walks.setdefault(symbol, Walk(symbol)), self.minute()
        walk.extend(now)
        return walk, now

    def price(self, symbol):
        walk, now = self.walk(symbol)
        return Decimal(walk.closes[now])

    def match(self):
        """Fills the open orders the price has reached; a real broker does this on its own."""
        for row in self.orders:
            if row["status"] != "open":
                continue
            price = self.price(row["symbol"])
            if row["limit"] is None or (price <= row["limit"] if row["side"] == "buy" else price >= row["limit"]):
                sign = 1 if row["side"] == "buy" else -1
                self.held[row["symbol"]] = self.held.get(row["symbol"], 0) + sign * row["quantity"]
                self.cash -= sign * row["quantity"] * price
                row |= {"status": "filled", "filled": row["quantity"], "average_price": price}

    def open_rows(self, side, symbol=None):
        return [r for r in self.orders if r["status"] == "open" and r["side"] == side and symbol in (None, r["symbol"])]

    def sellable(self, symbol):
        return self.held.get(symbol, 0) - sum(r["quantity"] for r in self.open_rows("sell", symbol))

    def connect(self, env):
        # A real broker: its login, and the account number it answers.
        if env != "demo":
            raise ValueError("the paper account is demo only")
        return "paper-1"

    def quote(self, symbol):
        return pyatl.Quote(price=self.price(symbol))

    def bars(self, symbol, interval, count):
        # A real broker: its chart endpoint; each bar stamped at its open, a minute bar only once it has closed.
        walk, now = self.walk(symbol)
        if interval == "1m":
            first = max(0, now - count)
            ends = range(first, now)
            rows = [
                (walk.opens[i], max(walk.opens[i], walk.closes[i]), min(walk.opens[i], walk.closes[i])) for i in ends
            ]
            volumes, step = [walk.volumes[i] for i in ends], 1
        else:
            first = max(0, now // MINUTES_A_DAY - count + 1)
            ends = [min((d + 1) * MINUTES_A_DAY - 1, now) for d in range(first, now // MINUTES_A_DAY + 1)]
            rows = [(walk.day_open[i], walk.day_high[i], walk.day_low[i]) for i in ends]
            volumes, step = [walk.day_volume[i] for i in ends], MINUTES_A_DAY
        start = np.datetime64(self.origin.replace(tzinfo=None), "ns") + np.timedelta64(first * step, "m")
        opens, highs, lows = (np.array(column, dtype=float) for column in zip(*rows)) if rows else ([], [], [])
        return {
            "time": start + np.arange(len(volumes)) * np.timedelta64(step, "m"),
            "open": opens,
            "high": highs,
            "low": lows,
            "close": np.array([walk.closes[i] for i in ends], dtype=float),
            "volume": np.array(volumes, dtype=float),
        }

    def holdings(self):
        self.match()
        return [pyatl.Position(symbol=s, quantity=q, sellable=self.sellable(s)) for s, q in self.held.items() if q]

    def buying_power(self):
        self.match()
        return self.cash - sum(r["quantity"] * (r["limit"] or 0) for r in self.open_rows("buy"))

    def instrument(self, symbol):
        return pyatl.Instrument(ticks=((Decimal(0), Decimal(1)),), lot_size=Decimal(1))

    def place(self, order):
        # A real broker: its order endpoint; raise Refused only for the refusals its document lists.
        self.match()
        price = self.price(order.symbol) if order.limit is None else order.limit
        if order.side == "buy" and order.quantity * price > self.buying_power():
            raise pyatl.Refused("NO_CASH", "not enough cash")
        if order.side == "sell" and order.quantity > self.sellable(order.symbol):
            raise pyatl.Refused("NO_HOLDING", "not enough to sell")
        # The broker's order number; a broker numbering orders per symbol answers f"{order.symbol}:{number}".
        reference = str(len(self.orders) + 1)
        self.orders.append(
            vars(order) | {"reference": reference, "status": "open", "ordered_at": self.now(), "filled": Decimal(0)}
        )
        self.match()
        return reference

    def cancel(self, reference, order):
        # A real broker: its cancel endpoint.
        self.match()
        row = next((r for r in self.orders if r["reference"] == reference), None)
        if row is None or row["status"] != "open":
            raise pyatl.Refused("NOT_OPEN", f"order {reference} is not open")
        row["status"] = "canceled"

    def working_orders(self):
        # A real broker: its open-order list, every page of it.
        self.match()
        return [pyatl.OpenOrder(**row) for row in self.orders if row["status"] == "open"]

    def order_history(self, start, end):
        # A real broker: its order history from `start` to `end`, every page of it.
        self.match()
        return [pyatl.PastOrder(**row) for row in self.orders if start <= row["ordered_at"].date() <= end]

    def calendar(self, start):
        # A real broker: its market calendar; this market is open every day, all day.
        return [pyatl.TradingDay(date=start + timedelta(days=i), open=True) for i in range(7)]


class Swing:
    """Holds 10 of a symbol after a minute it fell, nothing after one it rose."""

    def __init__(self):
        self.last = {}

    def on_bar(self, ctx, bar):
        last, self.last[bar.symbol] = self.last.get(bar.symbol), bar.close
        if last is not None and bar.close != last:
            ctx.target(bar.symbol, 10 if bar.close < last else 0)


def main():
    broker, journal = PaperBroker(), Path(tempfile.mkdtemp()) / "paper.jsonl"
    print("trading PAPER1 and PAPER2 each minute; Ctrl-C stops the run")
    result = pyatl.trade(Swing(), ["PAPER1", "PAPER2"], broker=broker, interval="1m", journal=journal)
    print(f"ending: {result.ending}, refused: {result.refused}, journal: {journal}")
    print(f"cash {broker.cash}, held {broker.held}, orders {len(broker.orders)}")


if __name__ == "__main__":
    main()
