"""The run at a broker, rehearsed on the mock broker, and the logins, the lock and the journal's scope, offline."""

import getpass
import json
import os
import signal
import sys
import traceback
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

import pyatl
from pyatl import _brokers
from pyatl._backtest import _series

A, B, C = "005930", "000660", "000270"  # the run trades A and B; C is the account's
KIS_REAL = {"app_key": "planted-key", "app_secret": "planted-secret", "demo": False}
KIS_DEMO = KIS_REAL | {"demo": True, "account_number": "12345678"}
BINANCE_KEY = "MC4CAQAwBQYDK2VwBCIEIIJEYWtGBrhACmb9Dvy+qa8WEf0lQOl1s4CLIAB9m89u"  # Binance's published example


@pytest.fixture(autouse=True)
def stored(monkeypatch, tmp_path):
    """The key store's logins by name, in memory in place of the user's own; an exception there is raised."""
    logins = {}

    def get_password(service, name):
        if isinstance(logins.get(name), Exception):
            raise logins[name]
        return json.dumps(logins[name]) if name in logins else None

    def set_password(service, name, text):
        logins[name] = json.loads(text)

    errors = SimpleNamespace(NoKeyringError=type("NoKeyringError", (RuntimeError,), {}))
    monkeypatch.setitem(sys.modules, "keyring", SimpleNamespace(get_password=get_password, set_password=set_password))
    monkeypatch.setitem(sys.modules, "keyring.errors", errors)
    for variable in ("XDG_CACHE_HOME", "XDG_STATE_HOME"):
        monkeypatch.setenv(variable, str(tmp_path / variable))

    def run():  # the runs' lock in this test's folder, not the user's
        asked = _brokers.BrokerRun()
        asked.lock_folder = str(tmp_path / "잠금/pyatl")
        return asked

    monkeypatch.setattr(pyatl._trade, "_broker_module", lambda: SimpleNamespace(BrokerRun=run, trade=_brokers.trade))
    for variable in os.environ:  # a login from the environment would reach the broker
        if variable.split("_")[0].lower() in (*_brokers.names(), "toss"):
            monkeypatch.delenv(variable)
    return logins


def shown(error):
    """All that a traceback or a debugger shows of an exception, but this file's own values."""
    text = "".join(traceback.format_exception(error))
    while error is not None:
        frames = traceback.walk_tb(error.__traceback__)
        text += repr(error) + "".join(repr(f.f_locals) for f, _ in frames if __file__ != f.f_code.co_filename)
        error = error.__cause__ or error.__context__
    return text


def start(broker, journal, **arguments):
    """Starts a run; with a folder for a journal it is refused after the logins and the lock, before anything is sent."""
    pyatl.trade(Plan({}), [A], broker=broker, interval="1m", journal=journal, **arguments)


class Plan:
    """Calls `steps[hour](ctx)` on A's bar of that hour."""

    def __init__(self, steps):
        self.steps = steps

    def on_bar(self, ctx, bar):
        if bar.symbol == A:
            self.steps.get(int(bar.close) - 100, lambda ctx: None)(ctx)


def rest(ctx):
    ctx.buy(A, 1, limit=90)


def stop(ctx):
    raise KeyboardInterrupt


@pytest.fixture(scope="module")
def rehearse(rehearsal):
    """Runs (strategy, journal[, fault]) in turn on hourly bars; step 2 is the first that trades, step 3 a new day."""
    close = 100.0 + np.arange(9)
    bars = {"time": np.datetime64("2024-01-02T00", "ns") + np.arange(9) * np.timedelta64(1, "h")}
    bars |= {"open": close, "high": close, "low": close, "close": close, "volume": close}
    series = [_series(symbol, bars, "1h", "open", 4) for symbol in (A, B, C)]

    def run(*runs, unique=False, cash=None, exposure=None):
        runs = [(plan, str(path), *(fault or [""])) for plan, path, *fault in runs]
        return rehearsal.rehearse(runs, series, unique, cash, exposure)

    run.gate_steps = lambda: rehearsal.gate_steps(series)
    run.first_decision = lambda plan, warmup, journal, fault: rehearsal.first_decision(
        plan, series, warmup, str(journal), fault
    )
    run.interrupted = lambda plan, journal, owed: rehearsal.interrupted(plan, series, str(journal), owed)
    return run


def sent(journal, detail=False):
    """The journal's (symbol, action, outcome[, detail]) for each answer."""
    lines = [json.loads(line) for line in Path(journal).read_text().splitlines()[1:]]
    answers = [e for e in lines if e["outcome"] in ("accepted", "rejected")]
    return [(e["symbol"], e["action"], e["outcome"], *([e.get("detail", "")] if detail else [])) for e in answers]


def prices(journal):
    return [float(e["price"]) for e in map(json.loads, Path(journal).read_text().splitlines()[1:]) if "price" in e]


def test_the_run_cancels_its_own_order_and_withdraws_it_at_ctrl_c(rehearse, tmp_path):
    journal, later = tmp_path / "run.jsonl", []
    (result,) = rehearse((Plan({3: rest, 5: lambda ctx: ctx.target(A, 0), 6: rest, 7: stop, 8: later.append}), journal))
    assert (result["ending"], result["orders"], result["open_orders"], later) == ("clean", None, [], [])
    assert sent(journal) == [(A, "place", "accepted"), (A, "cancel", "accepted")] * 2


def test_ctrl_c_leaves_anothers_order_and_reports_it(rehearse, tmp_path):
    """The other order holds A; B's limit keeps 8 places on the broker's free grid, not KRX's."""
    journal = tmp_path / "run.jsonl"
    plan = Plan({3: lambda ctx: ctx.buy(B, 1, limit=90.125), 5: lambda ctx: ctx.target(A, 1), 7: stop})
    (result,) = rehearse((plan, journal, "hand order"))
    assert (result["ending"], [(row["symbol"], row["quantity"]) for row in result["open_orders"]]) == (
        "clean",
        [(A, 2)],
    )
    held = [(A, "cancel", "rejected"), (A, "place", "rejected"), (A, "cancel", "rejected")]
    assert sent(journal) == [(B, "place", "accepted"), *held, (B, "cancel", "accepted")]
    assert 90.125 in prices(journal)


def test_an_order_resting_at_the_start_refuses_it(rehearse, tmp_path):
    with pytest.raises(RuntimeError, match=f"an order rests on {A} .*cancel it, then start again"):
        rehearse((Plan({3: stop}), tmp_path / "one.jsonl", "hand order"), (Plan({}), tmp_path / "two.jsonl"))


def test_a_cancel_the_broker_refuses_is_sent_again_at_the_stop(rehearse, tmp_path):
    journal = tmp_path / "run.jsonl"
    (result,) = rehearse((Plan({3: rest, 5: lambda ctx: ctx.target(A, 0), 7: stop}), journal, "refused cancel"))
    assert sent(journal) == [(A, "place", "accepted"), (A, "cancel", "rejected"), (A, "cancel", "accepted")]
    assert (result["ending"], result["open_orders"]) == ("clean", [])


def test_an_order_outlives_its_day_only_where_its_reference_is_unique(rehearse, tmp_path):
    """Placed on one market day, withdrawn on the next: allowed only where references are unique."""
    plan = Plan({2: rest, 4: lambda ctx: ctx.target(A, 0), 6: stop})
    (result,) = rehearse((plan, tmp_path / "unique.jsonl"), unique=True)
    assert (result["ending"], sent(tmp_path / "unique.jsonl")[1:]) == ("clean", [(A, "cancel", "accepted")])
    with pytest.raises(RuntimeError, match=f"did not end cleanly.*resting: buy 1 {A}"):
        rehearse((plan, tmp_path / "daily.jsonl"))
    cancels = [answer for answer in sent(tmp_path / "daily.jsonl", True) if answer[1] == "cancel"]
    assert cancels and all(detail.startswith("not sent") for *_, detail in cancels)


def test_a_run_with_cash_goes_on_with_its_balance(rehearse, tmp_path):
    """The first run spends about 309 of 1000; 7 at 110 then fits only a new run."""
    journal, buy = tmp_path / "run.jsonl", lambda ctx: ctx.buy(A, 7, limit=110)
    first, second, fresh = rehearse(
        (Plan({2: lambda ctx: ctx.buy(A, 3, limit=110), 3: stop}), journal),
        (Plan({4: buy, 5: stop}), journal),
        (Plan({6: buy, 7: stop}), tmp_path / "new.jsonl"),
        cash="1000",
    )
    assert (first["refused"], second["refused"], fresh["refused"]) == (0, 1, 0)
    assert 1000 - 3 * 110 <= first["cash"] == second["cash"] < 1000 and fresh["cash"] < 1000 - 7 * 100


def test_another_order_outside_the_run_counts_to_its_exposure(rehearse, tmp_path):
    """C's resting 20 at 50 and B's 1 at 110 pass 1050 together."""
    journal = tmp_path / "run.jsonl"
    plan = Plan({3: lambda ctx: ctx.buy(B, 1, limit=110), 5: stop})
    (result,) = rehearse((plan, journal, "outside"), exposure="1050")
    assert (result["ending"], result["refused"], (B, "place", "accepted") in sent(journal)) == ("clean", 1, False)


def test_a_duplicated_reference_does_not_offset_a_refused_cancel(rehearse, tmp_path):
    """At the stop the broker refuses A's cancel, and C's order is listed twice."""
    plan = Plan({3: rest, 5: stop})
    with pytest.raises(RuntimeError, match="did not end cleanly: not every order could be withdrawn"):
        rehearse((plan, tmp_path / "run.jsonl", "outside duplicate refused cancel"))


def test_the_gate_holds_a_symbol_while_a_refused_cancel_is_listed(rehearse):
    assert rehearse.gate_steps() == [True] * 9


@pytest.mark.parametrize("fault", ["unfinished", "unfinished late"])
def test_the_first_decision_sees_warmup_finished_bars(rehearse, tmp_path, fault):
    """Bar warmup + 3 is the first to end after the start; the broker lists the bar in progress; "late" polls after."""
    for warmup in (0, 1, 3):
        seen = []
        plan = SimpleNamespace(
            on_bar=lambda ctx, bar, seen=seen: seen.append(int(bar.close) - 100) if bar.symbol == A else None
        )
        rehearse.first_decision(plan, warmup, tmp_path / f"{warmup}.jsonl", fault)
        before = seen[: seen.index(warmup + 3)]
        assert len(before) >= warmup and before == list(range(warmup + 3 - len(before), warmup + 3)), seen


def test_ctrl_c_at_a_reference_read_stops_cleanly_unless_an_order_is_owed(rehearse, tmp_path):
    """The broker lists no order; the second journal holds a buy sent with no answer."""
    before = signal.signal(signal.SIGINT, signal.default_int_handler)  # also where started with Ctrl-C ignored
    try:
        clean = "clean: Ctrl-C while reference data for 005930 waited to be read again"
        assert rehearse.interrupted(Plan({}), tmp_path / "clean.jsonl", False)["ending"] == clean
        owed = r"an order is not accounted for: Ctrl-C .*; owed: buy 1 005930 \(journal id dead-1\)"
        with pytest.raises(RuntimeError, match=owed):
            rehearse.interrupted(Plan({}), tmp_path / "owed.jsonl", True)
    finally:
        signal.signal(signal.SIGINT, before)


def test_ctrl_c_during_a_place_sends_no_second_order(rehearse, tmp_path):
    """Nothing but the gate looks for it between the two."""
    journal = tmp_path / "run.jsonl"

    def both(ctx):
        rest(ctx)
        ctx.buy(B, 1, limit=90)

    before = signal.signal(signal.SIGINT, signal.default_int_handler)
    try:
        (result,) = rehearse((Plan({3: both}), journal, "ctrl-c"))
    finally:
        signal.signal(signal.SIGINT, before)
    assert (result["ending"], result["refused"]) == ("clean", 1)
    assert sent(journal) == [(A, "place", "accepted"), (B, "place", "rejected"), (A, "cancel", "accepted")]


def test_a_target_is_priced_off_its_last_close(tmp_path):
    days = 10
    close = np.full(days, 10_000.0)
    frame = {"time": np.datetime64("2024-01-01", "ns") + np.arange(days) * np.timedelta64(1, "D")}
    frame |= {"open": close, "high": close, "low": close, "close": close, "volume": close}

    class Target:
        def on_start(self, ctx):
            ctx.target(A, 5)  # no close yet: refused

        def on_bar(self, ctx, bar):
            ctx.target(A, 10)

    result = pyatl.trade(Target(), {A: frame}, journal=tmp_path / "run.jsonl", warmup=2, limit_offset=0.01, market="kr")
    lines = [json.loads(line) for line in (tmp_path / "run.jsonl").read_text().splitlines()[1:]]
    assert {(line["type"], float(line["price"])) for line in lines if line["action"] == "place"} == {("LIMIT", 10100)}
    assert (result.refused, result.positions) == (1, {A: 10})
    with pytest.raises(ValueError, match="limit_offset is at least 0 and below 0.3"):
        pyatl.trade(Target(), {A: frame}, journal=tmp_path / "two.jsonl", limit_offset=0.3)


def test_every_broker_stores_each_login_it_takes(stored, monkeypatch):
    names = set()
    for broker in _brokers.names():
        for env in (None, "real"):
            try:
                _, prompts = _brokers.login_prompts(broker, env)
            except ValueError:
                continue
            key = BINANCE_KEY if broker == "binance" else "12345678"
            answers = ["" if "Enter" in prompt else key if prompt == "secret key" else "12345678" for prompt in prompts]
            typed = iter(answers)
            monkeypatch.setattr(getpass, "getpass", lambda prompt, typed=typed: next(typed))
            pyatl.login(broker, env)
            ((name, document),) = stored.items()
            fields = [prompt.split(" (")[0].replace(" ", "_") for prompt, answer in zip(prompts, answers) if answer]
            assert name.startswith(f"{broker}/") and set(document) - {"demo"} == set(fields)
            names.add(name)
            stored.clear()
    assert {f"{broker}/{env}" for broker in ("kis", "kiwoom", "alpaca", "binance") for env in ("demo", "real")} < names


def test_real_money_needs_env_real_written_out(tmp_path):
    for broker in _brokers.names():
        with pytest.raises(ValueError, match="has no demo|no login is stored|give cash"):
            start(broker, tmp_path)
    for broker in _brokers.names():
        with pytest.raises(ValueError, match=f"no login is stored as {broker}/real|give cash"):
            start(broker, tmp_path, env="real")
    with pytest.raises(ValueError, match="env 'demo' is not available at upbit; use 'real'"):
        start("upbit", tmp_path, env="demo")


def test_a_real_kis_run_reads_its_own_login_only(stored, monkeypatch, tmp_path):
    monkeypatch.setenv("KIS_DEMO_ACCOUNT_NUMBER", "12345678")
    stored["kis/real"] = KIS_REAL  # stored to read market data
    with pytest.raises(ValueError, match="account_number"):
        start("kis", tmp_path, env="real")
    stored["kis/real"] = KIS_REAL | {"account_number": "12345678"}
    with pytest.raises(ValueError, match="journal"):
        start("kis", tmp_path, env="real")


def test_a_login_is_stored_first_and_its_values_never_shown(stored, monkeypatch, tmp_path):
    monkeypatch.setenv("UPBIT_API_KEY", "planted-key")
    with pytest.raises(ValueError, match="set UPBIT_API_KEY and UPBIT_SECRET_KEY") as caught:
        start("upbit", tmp_path, env="real")
    monkeypatch.setenv("UPBIT_SECRET_KEY", "planted-secret")
    with pytest.raises(ValueError, match="journal") as later:
        start("upbit", tmp_path, env="real")
    stored["kis/demo"] = KIS_REAL
    with pytest.raises(ValueError, match="stored as kis/demo is not for env 'demo'") as wrong:
        start("kis", tmp_path)
    stored["kis/demo"] = OSError("planted")
    with pytest.raises(RuntimeError, match="could not be read .OSError") as failed:
        start("kis", tmp_path)
    assert all("planted" not in shown(error.value) for error in (caught, later, wrong, failed))


def test_a_kis_demo_run_reads_both_logins_from_variables(stored, monkeypatch, tmp_path):
    for variable in ("KIS_DEMO_API_KEY", "KIS_DEMO_SECRET_KEY"):
        monkeypatch.setenv(variable, "planted-demo")
    with pytest.raises(ValueError, match="KIS_DEMO_ACCOUNT_NUMBER"):
        start("kis", tmp_path)
    monkeypatch.setenv("KIS_DEMO_ACCOUNT_NUMBER", "12345678")
    with pytest.raises(ValueError, match="set KIS_API_KEY and KIS_SECRET_KEY$"):
        start("kis", tmp_path)
    for variable in ("KIS_API_KEY", "KIS_SECRET_KEY"):
        monkeypatch.setenv(variable, "planted-real")
    with pytest.raises(ValueError, match="journal"):
        start("kis", tmp_path)


def test_one_run_at_a_time_takes_any_journal(stored, tmp_path):
    stored.update({"kis/demo": KIS_DEMO, "kis/real": KIS_REAL})
    with pytest.raises(ValueError, match="journal"):
        start("kis", tmp_path)
    lock = tmp_path / "잠금/pyatl/kis-demo.lock"
    assert lock.exists()
    if sys.platform == "win32":
        return  # no fcntl and no file modes
    import fcntl

    with lock.open() as held:
        fcntl.flock(held, fcntl.LOCK_EX)
        for journal in (tmp_path, tmp_path / "XDG_STATE_HOME"):
            with pytest.raises(RuntimeError, match="another pyatl run trades at kis-demo"):
                start("kis", journal)
    assert (tmp_path / "잠금").stat().st_mode & 0o777 == 0o700


def test_the_account_is_in_the_journals_scope(stored, tmp_path):
    journal = tmp_path / "거래 기록.jsonl"
    close = np.full(3, 100.0)
    days = {"time": np.datetime64("2024-01-01", "ns") + np.arange(3) * np.timedelta64(1, "D")}
    days |= {"open": close, "high": close, "low": close, "close": close, "volume": close}
    pyatl.trade(Plan({0: lambda ctx: ctx.target(A, 1)}), {A: days}, journal=journal)
    assert "mock:pyatl" in journal.read_text().splitlines()[0]  # else the start below would go on to the broker
    scopes = []
    for account in ("11111111", "22222222", "11111111"):
        stored.update({"kis/demo": KIS_DEMO | {"account_number": account}, "kis/real": KIS_REAL})
        with pytest.raises(ValueError, match="belongs to mock:pyatl, not to kis-demo-") as caught:
            start("kis", journal)
        scopes.append(str(caught.value).rsplit(" ", 1)[1])
    assert scopes[0] != scopes[1] and scopes[0] == scopes[2]
    stored["kis/real"] = KIS_REAL | {"account_number": "11111111"}
    with pytest.raises(ValueError, match="belongs to mock:pyatl, not to kis-real-"):
        start("kis", journal, env="real")
