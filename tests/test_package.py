import dataclasses
import inspect
import math
import re
import shutil
import subprocess
import sys

import pytest

import pyatl
from pyatl import _core


def test_the_library_version_is_reported():
    assert re.fullmatch(r"\d+\.\d+\.\d+(\.\d+)?", pyatl.algotradelib_version)


def test_backtest_is_the_function_not_a_module():
    assert callable(pyatl.backtest)
    assert inspect.isfunction(pyatl.backtest)
    assert pyatl._backtest.backtest is pyatl.backtest


@pytest.mark.parametrize("name", [n for n in pyatl.__all__ if n not in ("algotradelib_version", "__version__")])
def test_every_public_name_is_documented(name):
    doc = inspect.getdoc(getattr(pyatl, name)) or ""
    assert doc.strip(), name
    if name in ("backtest", "Replay", "login", "trade"):
        assert "Parameters\n----------" in doc, name
    if name in ("BacktestResult", "Replay", "TradeResult", "Bar", "Context"):
        # A class with attributes documents them in its own section; quartodoc otherwise links a summary table
        # to attribute sections it does not render.
        assert "Attributes\n----------" in doc, name
    if name == "BacktestResult":
        # Each field needs its own `name : type` line (several names may share one), not a mention anywhere.
        section = doc.split("Attributes\n----------\n", 1)[1]
        headers = [line.split(" : ")[0] for line in section.splitlines() if " : " in line and not line.startswith(" ")]
        entries = {entry.strip() for header in headers for entry in header.split(",")}
        undocumented = [field.name for field in dataclasses.fields(pyatl.BacktestResult) if field.name not in entries]
        assert not undocumented, undocumented


@pytest.mark.parametrize(
    "cls, members",
    [
        (pyatl.Bar, ["symbol", "time", "open", "high", "low", "close", "volume"]),
        (pyatl.Context, ["now", "target", "position", "cash"]),
    ],
)
def test_every_binding_member_is_documented(cls, members):
    for member in members:
        assert (inspect.getdoc(getattr(cls, member)) or "").strip(), f"{cls.__name__}.{member}"


@pytest.mark.skipif(sys.platform != "darwin" or shutil.which("otool") is None, reason="macOS's otool")
def test_the_extension_links_only_system_libraries_on_macos():
    listing = subprocess.run(["otool", "-L", _core.__file__], capture_output=True, text=True, check=True).stdout
    libraries = [line.split()[0] for line in listing.splitlines()[1:] if line.strip()]
    assert libraries and all(lib.startswith(("/usr/lib/", "/System/")) for lib in libraries), libraries


def test_the_old_module_path_still_imports_and_unpickles():
    import importlib
    import pickle

    import numpy as np
    import pandas as pd

    from pyatl.backtest import BacktestResult, backtest  # noqa: F401

    assert importlib.import_module("pyatl.backtest") is pyatl._backtest
    assert callable(pyatl.backtest)

    class Hold:
        def on_bar(self, ctx, bar):
            ctx.target(bar.symbol, 1)

    frame = pd.DataFrame(
        {"open": [1.0, 2.0], "high": [1.0, 2.0], "low": [1.0, 2.0], "close": [1.0, 2.0], "volume": [1.0, 1.0]},
        index=pd.date_range("2024-01-01", periods=2),
    )
    result = pyatl.backtest(Hold(), {"005930": frame})
    # A pickle names the class's module; one made when the class lived in pyatl.backtest names that path.
    old = pickle.dumps(result, protocol=0).replace(b"pyatl._backtest", b"pyatl.backtest")
    assert b"pyatl.backtest\n" in old
    loaded = pickle.loads(old)
    assert loaded.closing_equity == result.closing_equity
    assert np.array_equal(loaded.equity["equity"], result.equity["equity"])

    # A result from before the caveat fields and periods_per_year: it unpickles, prints and converts with defaults.
    added = ["expired_day_orders", "multiple_instruments", "cost_totals_incomplete", "volume_ignored"]
    added += ["bar_tape_unverified", "sellable_is_whole_holding", "buying_power_is_ledger_cash", "periods_per_year"]
    earlier = {name: value for name, value in vars(result).items() if name not in added}
    earlier["annualized_sharpe"] = 1.5  # what an older result saved, with no count beside it
    saved = object.__new__(BacktestResult)
    vars(saved).update(earlier)
    loaded = pickle.loads(pickle.dumps(saved))
    assert loaded.expired_day_orders is None and loaded.multiple_instruments is None
    assert loaded.volume_ignored is True and loaded.bar_tape_unverified is True
    assert loaded.sellable_is_whole_holding is True and loaded.buying_power_is_ledger_cash is True
    assert math.isnan(loaded.periods_per_year) and loaded.annualized_sharpe == 1.5
    assert "periods_per_year=nan" in repr(loaded) and dataclasses.asdict(loaded)["cost_totals_incomplete"] is None
    assert BacktestResult(**earlier).closing_equity == result.closing_equity  # an older caller's arguments
