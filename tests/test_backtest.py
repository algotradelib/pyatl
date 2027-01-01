import math
import re

import numpy as np
import pandas as pd
import pytest

import pyatl


def frame(closes, start="2024-01-01"):
    """Daily bars whose open, high, low and close are all `closes`."""
    closes = np.asarray(closes, dtype=float)
    return pd.DataFrame(
        {"open": closes, "high": closes, "low": closes, "close": closes, "volume": np.full(len(closes), 1000.0)},
        index=pd.date_range(start, periods=len(closes), freq="D"),
    )


class TargetAt:
    """Targets `quantity` on bar `on` and 0 on bar `off` (by count)."""

    def __init__(self, on, off, quantity=10):
        self.on, self.off, self.quantity, self.seen = on, off, quantity, 0

    def on_bar(self, ctx, bar):
        if self.seen == self.on:
            ctx.target(bar.symbol, self.quantity)
        elif self.seen == self.off:
            ctx.target(bar.symbol, 0)
        self.seen += 1


def test_a_target_fills_at_the_next_bar_open():
    data = {"005930": frame([100, 110, 120, 130, 140, 150, 160])}
    result = pyatl.backtest(TargetAt(on=0, off=3), data, market="kr")
    assert result.bars == 7
    assert list(result.fills["side"]) == ["buy", "sell"]
    assert list(result.fills["quantity"]) == [10, 10]
    assert list(result.fills["price"]) == [110, 140]  # bar 1's and bar 4's open
    ids = result.fills["order_id"]
    assert all(isinstance(i, str) and i for i in ids) and len(set(ids)) == 2
    assert list(result.fills["tag"]) == ["pyatl", "pyatl"]
    assert float(result.closing_equity) == 100_000_000 + 10 * (140 - 110)
    assert result.halted is None


def test_costs_are_charged():
    data = {"005930": frame([100, 100, 100, 100])}
    result = pyatl.backtest(TargetAt(on=0, off=1, quantity=1000), data, commission=0.001, sell_tax=0.002, market="kr")
    # 0.1 % on each 100,000 fill, 0.2 % tax on the sale
    assert float(result.closing_equity) == pytest.approx(100_000_000 - 100 - 100 - 200)


def test_on_bars_receives_every_symbol_for_a_period():
    class Slices:
        def __init__(self):
            self.sizes = []

        def on_bars(self, ctx, bars):
            self.sizes.append(sorted(b.symbol for b in bars))

    strategy = Slices()
    pyatl.backtest(strategy, {"005930": frame([1, 2, 3]), "000660": frame([4, 5, 6])})
    assert strategy.sizes == [["000660", "005930"]] * 3


def test_position_and_cash_follow_the_fills():
    class Watch(TargetAt):
        def __init__(self):
            super().__init__(on=0, off=99)
            self.positions, self.cash = [], []

        def on_bar(self, ctx, bar):
            self.positions.append(ctx.position(bar.symbol))
            self.cash.append(ctx.cash())
            super().on_bar(ctx, bar)

    strategy = Watch()
    pyatl.backtest(strategy, {"005930": frame([100, 110, 120])}, market="kr")
    assert strategy.positions == [0, 10, 10]
    assert strategy.cash[0] == 100_000_000
    assert strategy.cash[1] == 100_000_000 - 10 * 110


def test_on_stop_is_called_after_the_last_bar():
    class Lifecycle:
        def __init__(self):
            self.calls = []

        def on_bar(self, ctx, bar):
            self.calls.append("bar")

        def on_stop(self, ctx):
            self.calls.append("stop")

    strategy = Lifecycle()
    pyatl.backtest(strategy, {"005930": frame([1, 2])})
    assert strategy.calls == ["bar", "bar", "stop"]


def test_an_exception_in_the_strategy_reaches_the_caller():
    class Broken:
        def on_bar(self, ctx, bar):
            raise ZeroDivisionError("from the strategy")

    with pytest.raises(ZeroDivisionError, match="from the strategy"):
        pyatl.backtest(Broken(), {"005930": frame([1, 2])})


def test_a_refused_buy_or_sell_leaves_nothing_behind():
    nan, inf = float("nan"), float("inf")

    class Refused:
        def __init__(self):
            self.seen = 0

        def on_bar(self, ctx, bar):
            self.seen += 1
            if self.seen == 1:
                for order in (ctx.buy, ctx.sell):
                    for quantity in (0, -1, 2**70):
                        with pytest.raises(ValueError, match="quantity"):
                            order("005930", quantity)
                    for quantity in (1.0, "1", None):
                        with pytest.raises(TypeError):
                            order("005930", quantity)
                    for limit in (0, -1.0, nan, inf, 1e30):
                        with pytest.raises(ValueError, match="limit"):
                            order("005930", 1, limit=limit)
                    with pytest.raises(ValueError, match="unknown symbol"):
                        order("000000", 1)
                with pytest.raises(ValueError, match="limit"):
                    ctx.buy("005930", 1, limit=0.5)  # rounds down to 0
                ctx.target("005930", 3)  # the refused calls did not count as orders
                with pytest.raises(ValueError, match="both a target and a buy or sell"):
                    ctx.buy("005930", 1)
            elif self.seen == 2:
                ctx.buy("005930", 1)
                with pytest.raises(ValueError, match="both a target and a buy or sell"):
                    ctx.target("005930", 0)

    result = pyatl.backtest(Refused(), {"005930": frame([100, 110, 120])}, market="kr")
    assert list(result.fills["quantity"]) == [3, 1]
    assert result.refused["symbol"] == [] and result.rejected["symbol"] == []


def test_ctx_outside_a_handler_raises():
    class Keep:
        def on_bar(self, ctx, bar):
            self.ctx = ctx

    strategy = Keep()
    pyatl.backtest(strategy, {"005930": frame([1, 2])})
    with pytest.raises(RuntimeError, match="only inside a strategy handler"):
        strategy.ctx.target("005930", 1)


def test_both_or_neither_bar_handler_is_refused():
    class Both:
        def on_bar(self, ctx, bar): ...
        def on_bars(self, ctx, bars): ...

    with pytest.raises(TypeError, match="not both"):
        pyatl.backtest(Both(), {"005930": frame([1])})
    with pytest.raises(TypeError, match="must define"):
        pyatl.backtest(object(), {"005930": frame([1])})


def test_integer_times_are_refused():
    data = {"time": np.arange(3), "high": [1.0] * 3, "low": [1.0] * 3, "close": [1.0] * 3, "volume": [1.0] * 3}
    with pytest.raises(TypeError, match="datetime64"):
        pyatl.backtest(TargetAt(0, 1), {"005930": data})


def test_a_dict_of_arrays_with_a_time_column_works():
    data = {
        "time": np.array(["2024-01-01", "2024-01-02", "2024-01-03"], dtype="datetime64[D]"),
        "high": [1.0, 2.0, 3.0],
        "low": [1.0, 2.0, 3.0],
        "close": [1.0, 2.0, 3.0],
        "volume": [1.0] * 3,
    }
    result = pyatl.backtest(TargetAt(0, 99, quantity=1), {"005930": data})
    assert result.bars == 3
    assert math.isnan(result.fills["price"][0]) is False


def test_unknown_interval_is_refused_with_examples():
    with pytest.raises(ValueError, match="unknown interval '2x': .* 1m, 5m, 1h or 1d"):
        pyatl.backtest(TargetAt(0, 1), {"005930": frame([1])}, interval="2x")
    with pytest.raises(ValueError, match="stamped at their close: 2d"):
        pyatl.backtest(TargetAt(0, 1), {"005930": frame([1])}, interval="2d", stamp="open")


def bars(opens, closes=None, start="2024-01-01"):
    closes = opens if closes is None else closes
    opens, closes = np.asarray(opens, dtype=float), np.asarray(closes, dtype=float)
    return pd.DataFrame(
        {
            "open": opens,
            "high": np.maximum(opens, closes),
            "low": np.minimum(opens, closes),
            "close": closes,
            "volume": np.full(len(opens), 1000.0),
        },
        index=pd.date_range(start, periods=len(opens), freq="D"),
    )


def test_sale_tax_is_reported_per_fill_and_in_total():
    result = pyatl.backtest(TargetAt(on=0, off=1, quantity=100), {"005930": bars([12000] * 4)}, sell_tax=0.002)
    assert list(result.fills["side"]) == ["buy", "sell"]
    assert list(result.fills["tax"]) == [0, pytest.approx(0.002 * 100 * 12000)]
    assert result.tax_paid == pytest.approx(0.002 * 100 * 12000)


def test_slippage_is_per_share_one_tick_and_already_in_the_price():
    # 12,000 KRW sits inside KRX's 10 KRW tick band (5,000 to 20,000), away from a band edge.
    result = pyatl.backtest(
        TargetAt(on=0, off=1, quantity=100), {"005930": bars([12000] * 4)}, slippage_ticks=1, market="kr"
    )
    assert list(result.fills["price"]) == [12010, 11990]
    assert list(result.fills["slippage"]) == [10, 10]
    assert result.slippage_paid == pytest.approx(10 * 100 * 2)


@pytest.mark.parametrize(
    ("given", "price", "slippage", "currency", "cash"),
    [
        ({}, 99.99, 0, "USD", "100000"),
        ({"price_rule": "us-equity"}, 99.99, 0.01, "USD", "100000"),
        ({"market": "kr"}, 99, 1, "KRW", "100000000"),
    ],
)
def test_the_market_decides_prices_cash_and_currency(given, price, slippage, currency, cash):
    class Once:
        seen = 0

        def on_bar(self, ctx, bar):
            self.seen += 1
            if self.seen == 1:
                ctx.buy(bar.symbol, 1, limit=99.99)
            elif self.seen == 2:
                ctx.sell(bar.symbol, 1)

    data = {"SPY": bars([100, 100, 100], [100, 90, 100])}
    result = pyatl.backtest(Once(), data, slippage_ticks=1, **given)
    assert list(result.fills["price"]) == [price, 100 - slippage]
    assert (result.currency, result.opening_equity) == (currency, cash)


@pytest.mark.parametrize(
    ("given", "message"),
    [({"market": "jp"}, "unknown market 'jp'"), ({"market": "kr", "price_rule": "us-equity"}, "for market 'us'")],
)
def test_an_unknown_market_or_rule_is_refused(given, message):
    with pytest.raises(ValueError, match=message):
        pyatl.backtest(TargetAt(0, 1), {"SPY": frame([1])}, **given)


def test_commission_paid_is_the_sum_of_the_fills():
    result = pyatl.backtest(
        TargetAt(on=0, off=2, quantity=100), {"005930": bars([12000, 12100, 12200, 12300])}, commission=0.00015
    )
    assert result.commission_paid == pytest.approx(float(np.sum(result.fills["commission"])))


def test_a_sale_of_shares_not_held_is_refused_with_the_library_reason():
    class Short:
        def __init__(self):
            self.n = 0

        def on_bar(self, ctx, bar):
            if self.n == 0:
                ctx.target(bar.symbol, -5)
            self.n += 1

    result = pyatl.backtest(Short(), {"005930": bars([100] * 3)})
    assert result.refused["symbol"] == ["005930"]
    assert result.refused["reason"] == ["quantity_not_sellable"]
    assert math.isnan(result.refused["limit"][0]) and math.isnan(result.refused["attempted"][0])
    assert result.rejected == {"symbol": [], "reason": []}
    assert len(result.fills["time"]) == 0


class ShortThenCover:
    """Targets -5 on the first bar and 0 on the third, recording the position it reads."""

    def __init__(self):
        self.n, self.positions = 0, []

    def on_bar(self, ctx, bar):
        self.positions.append(ctx.position(bar.symbol))
        if self.n == 0:
            ctx.target(bar.symbol, -5)
        elif self.n == 2:
            ctx.target(bar.symbol, 0)
        self.n += 1


def test_shorts_sell_shares_not_held_and_buy_them_back():
    strategy = ShortThenCover()
    result = pyatl.backtest(
        strategy, {"005930": bars([100, 100, 120, 120], [100, 100, 130, 120])}, cash=1000, shorts=True
    )
    assert result.refused["reason"] == []
    assert list(result.fills["side"]) == ["sell", "buy"]
    assert list(result.fills["quantity"]) == [5, 5]
    assert list(result.fills["price"]) == [100, 120]  # bar 1's and bar 3's open
    assert strategy.positions == [0, -5, -5, 0]  # a fill at a bar's open is held when the strategy sees that bar
    # The sale's proceeds are cash; the short is marked at the close, so equity falls as the price rises.
    assert list(result.equity["equity"]) == [1000, 1000, 1000 - 5 * 30, 1000 - 5 * 20]
    assert float(result.closing_equity) == 1000 - 5 * 20


def test_a_long_position_goes_short_in_one_sale():
    class LongThenShort:
        def __init__(self):
            self.n, self.positions = 0, []

        def on_bar(self, ctx, bar):
            self.positions.append(ctx.position(bar.symbol))
            ctx.target(bar.symbol, 10 if self.n == 0 else -5)
            self.n += 1

    strategy = LongThenShort()
    result = pyatl.backtest(strategy, {"005930": bars([100] * 4)}, shorts=True)
    assert list(result.fills["side"]) == ["buy", "sell"]
    assert list(result.fills["quantity"]) == [10, 15]
    assert strategy.positions == [0, 10, -5, -5]
    assert result.refused["reason"] == []


def test_a_short_sale_is_taxed_like_any_sale():
    result = pyatl.backtest(ShortThenCover(), {"005930": bars([100] * 4)}, sell_tax=0.002, shorts=True)
    assert list(result.fills["tax"]) == [pytest.approx(1.0), 0]  # 0.2 % of the 500 sold
    assert result.tax_paid == pytest.approx(1.0)


def test_shorts_is_a_bool():
    with pytest.raises(TypeError):
        pyatl.backtest(ShortThenCover(), {"005930": bars([100] * 4)}, shorts="yes")


# Every price distinct, so a reversed mapping or an ignored keyword shows.
OPENS, CLOSES = [100, 111, 122, 133], [105, 116, 127, 138]


def test_decision_close_fills_at_the_close_the_target_was_set_on():
    data = {"005930": bars(OPENS, CLOSES)}
    default = pyatl.backtest(TargetAt(on=0, off=2), data)
    preset = pyatl.backtest(TargetAt(on=0, off=2), data, fill="decision-close")
    assert list(default.fills["price"]) == [111, 133]  # bar 1's and bar 3's open
    assert list(preset.fills["price"]) == [105, 127]  # bar 0's and bar 2's close
    assert list(preset.fills["time"]) == list(default.fills["time"])  # still the next bar's period end
    assert (default.market_price_rule, default.market_fills_by_rule) == ("", 0)
    assert (preset.market_price_rule, preset.market_fills_by_rule) == ("decision-close", 2)
    explicit = pyatl.backtest(TargetAt(on=0, off=2), data, fill="next-open")
    assert list(explicit.fills["price"]) == [111, 133] and explicit.market_price_rule == ""


def test_decision_close_after_a_gap_takes_the_symbols_last_close():
    # 000660 has no bar on day 1; its target is set from 005930's bar that day.
    class FromOther:
        def __init__(self):
            self.n = 0

        def on_bar(self, ctx, bar):
            if bar.symbol == "005930":
                if self.n == 1:
                    ctx.target("000660", 10)
                self.n += 1

    gapped = bars([200, 300, 310], [210, 305, 315])
    gapped.index = pd.to_datetime(["2024-01-01", "2024-01-03", "2024-01-04"])
    data = {"005930": bars(OPENS, CLOSES), "000660": gapped}
    default = pyatl.backtest(FromOther(), data)
    preset = pyatl.backtest(FromOther(), data, fill="decision-close")
    assert list(default.fills["price"]) == [300]  # day 2's open
    assert list(preset.fills["price"]) == [210]  # day 0's close, outside day 2's range
    assert list(preset.fills["time"]) == list(default.fills["time"])


def test_decision_close_with_no_close_seen_fills_at_the_open_and_the_last_bar_stays_unfilled():
    # 000660 starts on day 1; its target is set from 005930's bar on day 0, and 005930's own on its last bar.
    class Early:
        def __init__(self):
            self.n = 0

        def on_bar(self, ctx, bar):
            if bar.symbol == "005930":
                if self.n == 0:
                    ctx.target("000660", 10)
                elif self.n == 3:
                    ctx.target("005930", 10)
                self.n += 1

    late = bars([200, 300, 310], [210, 305, 315], start="2024-01-02")
    result = pyatl.backtest(Early(), {"005930": bars(OPENS, CLOSES), "000660": late}, fill="decision-close")
    assert list(result.fills["symbol"]) == ["000660"]
    assert list(result.fills["price"]) == [200]  # day 1's open: no close of 000660 was known
    assert result.market_fills_by_rule == 1
    assert result.unfilled == 1


def test_a_decision_close_order_with_no_price_expires_with_its_session():
    # 000660 starts on day 1 with no open; its target is set from 005930's bar on day 0, before any 000660 price.
    class Early:
        def __init__(self):
            self.n = 0

        def on_bar(self, ctx, bar):
            if bar.symbol == "005930":
                if self.n == 0:
                    ctx.target("000660", 10)
                self.n += 1

    late = bars([300, 310, 320], start="2024-01-02")
    late.loc[late.index[0], "open"] = np.nan
    result = pyatl.backtest(Early(), {"005930": bars(OPENS, CLOSES), "000660": late}, fill="decision-close")
    assert result.expired_day_orders == 1
    assert result.unfilled == 0 and len(result.fills["time"]) == 0


def test_next_close_fills_at_the_next_bars_close():
    data = {"005930": bars(OPENS, CLOSES)}
    default = pyatl.backtest(TargetAt(on=0, off=2), data)
    preset = pyatl.backtest(TargetAt(on=0, off=2), data, fill="next-close")
    assert list(preset.fills["price"]) == [116, 138]  # bar 1's and bar 3's close
    assert list(preset.fills["time"]) == list(default.fills["time"])  # still the next bar's period end
    assert (preset.market_price_rule, preset.market_fills_by_rule) == ("next-close", 2)
    assert preset.halted is None


def test_next_close_on_a_weekly_bar_halts_without_a_fill():
    weekly = bars(OPENS, CLOSES)
    weekly.index = pd.date_range("2024-01-01", periods=4, freq="W-MON")
    result = pyatl.backtest(TargetAt(on=0, off=2), {"005930": weekly}, interval="1w", fill="next-close", market="kr")
    assert result.halted is not None and "'next-close'" in result.halted and "weekly" in result.halted
    assert len(result.fills["price"]) == 0
    assert result.market_fills_by_rule == 0
    assert float(result.closing_equity) == 100_000_000
    assert pyatl.backtest(TargetAt(on=0, off=2), {"005930": weekly}, interval="1w").halted is None


@pytest.mark.parametrize("fill", ["NEXT-CLOSE", "next_close", "NEXT-OPEN", "decision_close", ""])
def test_an_unknown_fill_is_refused(fill):
    message = f"unknown fill '{fill}' (next-open, decision-close, next-close)"
    with pytest.raises(ValueError, match=re.escape(message)):
        pyatl.backtest(TargetAt(on=0, off=2), {"005930": bars(OPENS, CLOSES)}, fill=fill)


def test_fill_is_a_str():
    with pytest.raises(TypeError):
        pyatl.backtest(TargetAt(on=0, off=2), {"005930": bars(OPENS, CLOSES)}, fill=None)


def test_a_target_on_the_last_bar_is_left_unfilled():
    result = pyatl.backtest(TargetAt(on=2, off=99, quantity=1), {"005930": bars([100] * 3)})
    assert result.unfilled == 1
    assert len(result.fills["time"]) == 0


def test_cash_below_zero_is_reported():
    result = pyatl.backtest(TargetAt(on=0, off=99, quantity=1000), {"005930": bars([100] * 3)}, cash=1000)
    assert result.lowest_cash == pytest.approx(1000 - 1000 * 100)


def test_an_unvalued_bar_is_counted_and_has_no_equity_point():
    # Cash near the exact decimal's maximum: two shares marked at 1,000,000 make a total that does not fit.
    data = {"005930": bars([70000] * 4, [70000, 70000, 70000, 1_000_000])}
    result = pyatl.backtest(TargetAt(on=0, off=99, quantity=2), data, cash="9223372036854000000", scale=0)
    assert result.halted is None
    assert result.bars == 4
    assert result.unvalued_bars == 1
    assert len(result.equity["equity"]) == 3


def test_sortino_and_turnover_come_from_the_library():
    closes = [12000, 12500, 11800, 12300, 11900, 12600]
    result = pyatl.backtest(TargetAt(on=0, off=4, quantity=100), {"005930": bars(closes)}, market="kr")
    assert math.isfinite(result.sortino)
    assert result.turnover > 0
    assert result.gaps == 0 and result.unvalued_bars == 0 and math.isnan(result.lowest_cash)


def test_costs_are_reported_even_with_no_equity_point():
    # One bar each; the order fills on 000660's bar of the same period, whose equity does not fit an exact decimal.
    def one_bar(close):
        return {
            "time": np.array(["2024-01-01"], dtype="datetime64[D]"),
            "open": [70000],
            "high": [max(70000, close)],
            "low": [min(70000, close)],
            "close": [close],
            "volume": [1000],
        }

    class Cross:
        def on_bar(self, ctx, bar):
            if bar.symbol == "005930":
                ctx.target("000660", 2)

    result = pyatl.backtest(
        Cross(),
        {"005930": one_bar(70000), "000660": one_bar(1_000_000)},
        cash="9223372036854000000",
        scale=0,
        commission="0.001",
        slippage_ticks=1,
        market="kr",
    )
    assert len(result.equity["equity"]) == 0 and result.unvalued_bars == 1
    assert len(result.fills["time"]) == 1
    assert result.commission_paid == pytest.approx(float(result.fills["commission"][0]))
    assert result.tax_paid == 0
    assert result.slippage_paid == pytest.approx(float(result.fills["slippage"][0]) * 2)
    # The caveats are read whether or not the curve has a point.
    assert not result.multiple_instruments and not result.cost_totals_incomplete and result.expired_day_orders == 0
    assert result.volume_ignored and result.bar_tape_unverified
    assert result.sellable_is_whole_holding and result.buying_power_is_ledger_cash


def test_a_target_the_runner_cannot_plan_is_rejected_with_the_library_reason():
    # Holding 1, a target of -2**63 makes a difference no exact decimal holds.
    class Overflow:
        def __init__(self):
            self.n = 0

        def on_bar(self, ctx, bar):
            ctx.target(bar.symbol, 1 if self.n == 0 else -(2**63))
            self.n += 1

    result = pyatl.backtest(Overflow(), {"005930": bars([1] * 3)}, scale=0)
    # One rejection for each callback after the first (the 2nd and 3rd bars).
    assert result.rejected == {"symbol": ["005930", "005930"], "reason": ["not_representable", "not_representable"]}
    assert result.halted is None


def test_a_polars_frame_works_and_its_time_zone_is_read_as_utc():
    pl = pytest.importorskip("polars")

    class Times:
        def __init__(self):
            self.times = []

        def on_bar(self, ctx, bar):
            self.times.append(bar.time)

    prices = {"open": [1.0, 2.0], "high": [1.0, 2.0], "low": [1.0, 2.0], "close": [1.0, 2.0], "volume": [1.0, 1.0]}
    naive = pl.DataFrame(
        {"time": pl.datetime_range(pl.datetime(2024, 1, 1), pl.datetime(2024, 1, 2), "1d", eager=True), **prices}
    )
    seoul = naive.with_columns(pl.col("time").dt.replace_time_zone("Asia/Seoul"))
    plain, zoned = Times(), Times()
    assert pyatl.backtest(plain, {"005930": naive}, stamp="close").bars == 2
    assert pyatl.backtest(zoned, {"005930": seoul}, stamp="close").bars == 2
    assert np.datetime64(plain.times[0], "ns") == np.datetime64("2024-01-01T00:00", "ns")
    assert np.datetime64(zoned.times[0], "ns") == np.datetime64("2023-12-31T15:00", "ns")  # 00:00 KST in UTC


def test_a_replay_finished_without_bars_has_empty_equity_text():
    class Nothing:
        def on_bar(self, ctx, bar):
            pass

    result = pyatl.Replay(Nothing(), ["005930"]).finish()
    assert result.bars == 0 and result.opening_equity == "" and result.closing_equity == ""
    assert math.isnan(result.periods_per_year) and math.isnan(result.annualized_sharpe)
    assert result.volume_ignored and result.bar_tape_unverified
    assert result.sellable_is_whole_holding and result.buying_power_is_ledger_cash


def test_the_library_period_returns_are_what_its_sharpe_uses():
    closes = [12000, 12500, 11800, 12300, 11900, 12600, 12100]
    result = pyatl.backtest(TargetAt(on=0, off=5, quantity=100), {"005930": bars(closes)})
    returns = result.equity["period_return"]
    assert len(returns) == len(result.equity["equity"])
    assert math.isnan(returns[0]) and np.isfinite(returns[1:]).all()
    valid = returns[~np.isnan(returns)]
    assert valid.mean() / valid.std(ddof=1) == pytest.approx(result.sharpe, rel=1e-12)


def test_the_return_after_an_unvalued_bar_is_missing():
    closes = [70000, 70000, 70000, 1_000_000, 70000]
    data = {"005930": bars([70000] * 5, closes)}
    result = pyatl.backtest(TargetAt(on=0, off=99, quantity=2), data, cash="9223372036854000000", scale=0)
    assert result.unvalued_bars == 1
    returns = result.equity["period_return"]
    assert len(returns) == 4  # five bars, one unvalued
    assert math.isnan(returns[0]) and math.isnan(returns[3])  # the point after the unvalued bar has none


def test_bars_ending_with_negative_cash_are_counted():
    result = pyatl.backtest(TargetAt(on=0, off=99, quantity=1000), {"005930": bars([100] * 4)}, cash=1000)
    assert result.overdrawn_bars > 0
    assert result.aborted == 0


def test_fills_on_close_stamped_weekly_bars_are_counted_as_unchecked():
    weekly = bars([100, 101, 102, 103])
    weekly.index = pd.date_range("2024-01-05", periods=4, freq="W-FRI")
    weekly_result = pyatl.backtest(TargetAt(on=0, off=99, quantity=1), {"005930": weekly}, interval="1w", stamp="close")
    daily_result = pyatl.backtest(TargetAt(on=0, off=99, quantity=1), {"005930": bars([100, 101, 102, 103])})
    assert len(weekly_result.fills["time"]) == 1 and weekly_result.unchecked_fill_causality == 1
    assert len(daily_result.fills["time"]) == 1 and daily_result.unchecked_fill_causality == 0


def test_equity_at_or_below_zero_before_the_end_leaves_no_sharpe():
    # 1,000 shares bought on 1,000 KRW of cash: a fall to 1 KRW takes equity below zero, a recovery brings it back.
    data = {"005930": bars([100, 100, 1, 100, 100])}
    result = pyatl.backtest(TargetAt(on=0, off=99, quantity=1000), data, cash=1000, scale=0)
    equity, returns = result.equity["equity"], result.equity["period_return"]
    below = np.flatnonzero(equity <= 0)
    assert below.size and below[0] + 1 < len(returns)
    assert math.isnan(returns[below[0] + 1])  # no return after a point at or below zero
    assert math.isnan(result.sharpe) and math.isnan(result.sortino)
    valid = returns[~np.isnan(returns)]
    # The remaining returns would give a ratio; the library gives none.
    assert math.isfinite(valid.mean() / valid.std(ddof=1))


def test_orders_cleared_by_a_halt_are_counted_as_aborted():
    # Cash at the exact decimal's minimum: the first buy cannot be booked, the replay halts, the other order is cleared.
    class Both:
        def __init__(self):
            self.n = 0

        def on_bars(self, ctx, bars):
            if self.n == 0:
                for bar in bars:
                    ctx.target(bar.symbol, 1)
            self.n += 1

    data = {"005930": bars([100] * 3), "000660": bars([100] * 3)}
    result = pyatl.backtest(Both(), data, cash="-9223372036854775807", scale=0)
    assert result.halted is not None
    assert result.aborted == 1 and result.unfilled == 0


def test_the_report_flags_reach_python():
    class Targets:
        """Targets `quantities[k]` of `symbol` on its k-th bar."""

        def __init__(self, symbol, quantities):
            self.symbol, self.quantities, self.n = symbol, quantities, 0

        def on_bar(self, ctx, bar):
            if bar.symbol == self.symbol:
                if self.n < len(self.quantities):
                    ctx.target(self.symbol, self.quantities[self.n])
                self.n += 1

    class Both:
        def on_bars(self, ctx, bars):
            for bar in bars:
                ctx.target(bar.symbol, 1)

    data = {"005930": bars([100] * 3), "000660": bars([200] * 3)}
    one = pyatl.backtest(Targets("005930", [1]), data)
    assert len(one.fills["time"]) == 1 and not one.multiple_instruments  # two symbols fed, one executed
    assert not one.cost_totals_incomplete and one.expired_day_orders == 0
    assert one.volume_ignored and one.bar_tape_unverified
    assert one.sellable_is_whole_holding and one.buying_power_is_ledger_cash
    assert pyatl.backtest(Both(), data).multiple_instruments

    # Each fill pays a minimum commission of 4e18 KRW: the third makes a sum no exact decimal holds.
    huge = pyatl.backtest(
        Targets("005930", [1, 0, 1]),
        {"005930": bars([100] * 4)},
        cash="9000000000000000000",
        min_commission="4000000000000000000",
        scale=0,
    )
    assert huge.halted is None and len(huge.fills["time"]) == 3
    assert huge.cost_totals_incomplete
    assert math.isnan(huge.commission_paid) and math.isnan(huge.tax_paid) and math.isnan(huge.slippage_paid)


def test_periods_per_year_are_counted_from_the_curve():
    def held(days, **settings):
        data = bars(np.round(12000 + 500 * np.sin(np.arange(len(days)))))
        data.index = days
        return pyatl.backtest(TargetAt(on=0, off=len(days) - 2, quantity=100), {"005930": data}, **settings)

    def years(result):
        times = result.equity["time"]
        return (int(times[-1]) - int(times[0])) / (365.25 * 86400e9)

    # Business days: counted from the curve, neither 245 nor 365.25.
    longer = held(pd.bdate_range("2024-01-02", "2024-03-29"))
    assert longer.periods_per_year == pytest.approx((len(longer.equity["time"]) - 1) / years(longer))
    assert longer.periods_per_year not in (pytest.approx(245), pytest.approx(365.25))
    assert longer.annualized_sharpe == pytest.approx(longer.sharpe * math.sqrt(longer.periods_per_year))
    # The caller's count is used at any span, and wins over the curve's own.
    given = held(pd.bdate_range("2024-01-02", "2024-01-31"), periods_per_year=250)
    assert given.periods_per_year == 250
    assert given.annualized_sharpe == pytest.approx(given.sharpe * math.sqrt(250))
    assert longer.periods_per_year != pytest.approx(250)
    assert held(pd.bdate_range("2024-01-02", "2024-03-29"), periods_per_year=250).periods_per_year == 250
    invalid = [(0, ValueError), (-1.0, ValueError), (math.nan, ValueError), (math.inf, ValueError)]
    invalid += [(-math.inf, ValueError), (True, TypeError), (False, TypeError), (np.bool_(True), TypeError)]
    invalid += [("250", TypeError)]
    for bad, error in invalid:
        with pytest.raises(error, match="periods_per_year"):
            held(pd.bdate_range("2024-01-02", "2024-01-31"), periods_per_year=bad)
    # A span longer than a signed 64-bit count of nanoseconds (Linux's clock) still counts.
    far = bars([100] * 4)
    far.index = pd.to_datetime(["1800-01-01", "1900-01-01", "2000-01-01", "2100-01-01"])
    wide = pyatl.backtest(TargetAt(on=0, off=99, quantity=1), {"005930": far})
    assert len(wide.equity["time"]) == 4 and wide.periods_per_year == pytest.approx(3 / years(wide))
    # Two closes one microsecond apart in 2250: an exact span, where floating seconds since the epoch are not.
    near = bars([100] * 2)
    near.index = pd.to_datetime(["2250-01-01 09:00:00.000000", "2250-01-01 09:00:00.000001"])
    tight = pyatl.backtest(TargetAt(on=99, off=99), {"005930": near}, interval="1m", stamp="close")
    assert len(tight.equity["time"]) == 2 and tight.periods_per_year == pytest.approx(31_557_600_000_000)
    one = pyatl.backtest(TargetAt(on=0, off=5), {"005930": bars([100])})
    assert math.isnan(one.periods_per_year) and math.isnan(one.annualized_sharpe)
