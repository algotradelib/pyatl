import json
import os
import shutil
import signal
import subprocess
import sys
import threading
import traceback
from pathlib import Path

import numpy as np
import pandas as pd
import pytest

import pyatl


def frame(closes, days=None):
    """Daily bars opening at the previous close."""
    closes = np.asarray(closes, dtype=float)
    opens = np.concatenate([closes[:1], closes[:-1]])
    days = pd.date_range("2024-01-01", periods=len(closes)) if days is None else pd.DatetimeIndex(days)
    return pd.DataFrame(
        {
            "open": opens,
            "high": np.maximum(opens, closes),
            "low": np.minimum(opens, closes),
            "close": closes,
            "volume": np.full(len(closes), 1000.0),
        },
        index=days,
    )


def journaled(path):
    """The journal's lines as (symbol, action, outcome)."""
    lines = [json.loads(line) for line in Path(path).read_text().splitlines()[1:]]
    return [(line["symbol"], line["action"], line["outcome"]) for line in lines]


class Crossover:
    def __init__(self):
        self.closes = {}

    def on_bar(self, ctx, bar):
        closes = self.closes.setdefault(bar.symbol, [])
        closes.append(bar.close)
        if len(closes) >= 8:
            ctx.target(bar.symbol, 100 if sum(closes[-3:]) / 3 > sum(closes[-8:]) / 8 else 0)


@pytest.fixture(scope="module")
def reference(tmp_path_factory):
    """The same rule as a C++ program, built against the installed library."""
    if shutil.which("cmake") is None:
        pytest.skip("needs CMake")
    build = tmp_path_factory.mktemp("reference")
    source = Path(__file__).parent / "reference"
    if subprocess.run(["cmake", "-S", source, "-B", build], check=False).returncode != 0:
        pytest.skip("needs a C++ compiler and an installed algotradelib")
    subprocess.run(["cmake", "--build", build, "--config", "Release"], check=True)
    return next(path for path in build.rglob("reference*") if path.is_file() and path.suffix in ("", ".exe"))


def test_fills_equal_a_cpp_run_of_the_same_rule(reference, tmp_path):
    rng = np.random.default_rng(3)
    data = {s: frame(np.round(50_000 + np.cumsum(rng.normal(0, 400, 60)), -2)) for s in ("005930", "000660")}
    result = pyatl.trade(
        Crossover(), data, journal=tmp_path / "run.jsonl", commission=0.00015, sell_tax=0.002, slippage_ticks=1
    )
    rows = "".join(
        f"{symbol} {day.value // 10**9} {bar.open:.0f} {bar.high:.0f} {bar.low:.0f} {bar.close:.0f}\n"
        for symbol, bars in data.items()
        for day, bar in bars.iterrows()
    )
    output = subprocess.run([reference], input=rows, capture_output=True, text=True, check=True).stdout
    expected = [line.split() for line in output.splitlines()]
    columns = ("time", "symbol", "side", "order_id", "quantity", "price", "commission", "tax")
    assert len(expected) >= 4
    assert result.ending == "clean"
    for name, values in zip(columns, zip(*expected), strict=True):
        kind = type(result.fills[name][0])
        assert list(result.fills[name]) == [kind(value) for value in values], name


@pytest.mark.parametrize("run", [pyatl.backtest, pyatl.trade])
def test_on_start_is_called_once_before_the_first_bar(run, tmp_path):
    class Lifecycle:
        def __init__(self):
            self.calls = []

        def on_start(self, ctx):
            self.calls.append("start")

        def on_bar(self, ctx, bar):
            self.calls.append("bar")

        def on_stop(self, ctx):
            self.calls.append("stop")

    strategy = Lifecycle()
    journal = {"journal": tmp_path / "run.jsonl"} if run is pyatl.trade else {}
    run(strategy, {"005930": frame([100, 110])}, **journal)
    assert strategy.calls == ["start", "bar", "bar", "stop"]


def test_a_warmup_target_is_not_sent_when_the_symbols_dates_differ(tmp_path):
    class Once:
        def on_bar(self, ctx, bar):
            if bar.close == 100:
                ctx.target(bar.symbol, 5)

    data = {
        "005930": frame([100, 110], days=["2024-01-02", "2024-01-04"]),
        "000660": frame([200, 210], days=["2024-01-03", "2024-01-04"]),
    }
    result = pyatl.trade(Once(), data, journal=tmp_path / "run.jsonl", warmup=1)
    assert len(result.orders["order_id"]) == 0


def test_refused_orders_are_counted(tmp_path):
    class Buys:
        def on_bar(self, ctx, bar):
            ctx.target(bar.symbol, 100)

    result = pyatl.trade(Buys(), {"005930": frame([100, 110])}, journal=tmp_path / "run.jsonl", cash=1_000)
    assert result.ending == "clean"
    assert len(result.orders["order_id"]) == 0
    assert result.refused > 0

    class BuysBeforeItsBar:
        def on_bar(self, ctx, bar):
            if bar.symbol == "005930":
                ctx.target("000660", 8)  # priced at the bar before: the checks pass it, the mock broker does not

    data = {"005930": frame([100, 100]), "000660": frame([100, 200])}
    result = pyatl.trade(BuysBeforeItsBar(), data, journal=tmp_path / "two.jsonl", cash=1_000, warmup=1)
    assert (result.ending, result.refused, len(result.orders["order_id"])) == ("clean", 1, 0)

    class SellsInOnStop:
        def on_bar(self, ctx, bar):
            ctx.target(bar.symbol, 5)

        def on_stop(self, ctx):
            ctx.target("005930", 0)

    result = pyatl.trade(SellsInOnStop(), {"005930": frame([100, 110])}, journal=tmp_path / "stop.jsonl")
    assert (result.ending, result.refused, result.positions) == ("clean", 1, {"005930": 5})


def test_an_exception_withdraws_the_run_and_sends_nothing_its_handler_asked_for(tmp_path):
    class Breaks:
        def __init__(self):
            self.calls = []

        def on_bar(self, ctx, bar):
            self.calls.append(bar.symbol)
            ctx.target(bar.symbol, 10)
            if bar.symbol == "000660":
                raise ZeroDivisionError("from the strategy")

        def on_stop(self, ctx):
            self.calls.append("stop")

    strategy, path = Breaks(), tmp_path / "run.jsonl"
    data = {symbol: frame([100, 110, 120]) for symbol in ("005930", "000660", "035420")}
    with pytest.raises(ZeroDivisionError, match="from the strategy") as caught:
        pyatl.trade(strategy, data, journal=path)
    assert traceback.extract_tb(caught.tb)[-1].name == "on_bar"
    assert not hasattr(caught.value, "__notes__")
    assert strategy.calls == ["005930", "000660"]
    lines = journaled(path)
    assert {symbol for symbol, _, _ in lines} == {"005930"}
    assert ("005930", "place", "accepted") in lines and ("005930", "cancel", "accepted") in lines

    with pytest.raises(ValueError, match="already holds a run"):
        pyatl.trade(Crossover(), data, journal=path)


@pytest.fixture
def ctrl_c():
    """Ctrl-C raises, also where the tests were started with it ignored (a background job)."""
    before = signal.signal(signal.SIGINT, signal.default_int_handler)
    yield
    signal.signal(signal.SIGINT, before)


@pytest.mark.skipif(sys.platform == "win32", reason="os.kill ends the process on Windows")
@pytest.mark.skipif("CI" in os.environ, reason="a real Ctrl-C depends on how the runner starts the tests")
def test_ctrl_c_between_handlers_withdraws_the_run(tmp_path, ctrl_c):
    class Interrupted:
        def __init__(self):
            self.calls = []

        def on_bar(self, ctx, bar):
            self.calls.append("bar")
            ctx.target(bar.symbol, 10)
            threading.Timer(0.05, os.kill, (os.getpid(), signal.SIGINT)).start()

        def on_stop(self, ctx):
            self.calls.append("stop")

    strategy, path = Interrupted(), tmp_path / "run.jsonl"
    years_apart = frame([100, 110], days=["2019-01-01", "2024-01-01"])  # no handler runs in between
    with pytest.raises(KeyboardInterrupt) as caught:
        pyatl.trade(strategy, {"005930": years_apart}, journal=path)
    assert not hasattr(caught.value, "__notes__")
    assert strategy.calls == ["bar"]
    assert ("005930", "cancel", "accepted") in journaled(path)
