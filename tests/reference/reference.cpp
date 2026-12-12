// test_trade.py's crossover in C++, on the library's live::trade over the mock broker: bars in, fills out.
#include <algotradelib/krx>
#include <algotradelib/live>
#include <algotradelib/mock>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace atl = algotradelib;

using TimePoint = std::chrono::system_clock::time_point;

constexpr std::chrono::minutes STEP{15};

struct Crossover {
  static constexpr std::size_t FAST = 3, SLOW = 8;
  std::map<std::string, std::vector<double>> closes_;

  template <class Ctx>
  void on_bar(Ctx& ctx, const atl::strategy::BarEvent& event) {
    auto& closes = closes_[event.instrument_.symbol_];
    closes.push_back(atl::analytics::to_scalar(event.bar_.close_));
    if (closes.size() < SLOW) {
      return;
    }
    const auto mean = [&](std::size_t n) {
      return std::accumulate(closes.end() - static_cast<std::ptrdiff_t>(n), closes.end(), 0.0) / static_cast<double>(n);
    };
    atl::strategy::TargetPosition target;
    target.instrument_ = event.instrument_;
    target.target_quantity_ = atl::Decimal64(mean(FAST) > mean(SLOW) ? 100 : 0, 0);
    ctx.submit(std::move(target));
  }
};

struct Clock : atl::mock::MarketClock {
  TimePoint end_;
  atl::runner::StopSource* stop_;

  Clock(atl::mock::Market& market, TimePoint end, atl::runner::StopSource& stop)
  : MarketClock(market), end_(end), stop_(&stop) {}

  void wait_for(std::chrono::nanoseconds duration) {
    MarketClock::wait_for(duration);
    if (end_ <= now()) {
      stop_->request(atl::runner::StopIntent::WITHDRAW);
    }
  }
};

int main() {
  std::vector<atl::BarSeries> bars;
  std::vector<atl::Instrument> instruments;
  std::string symbol, open, high, low, close;
  std::int64_t seconds = 0;
  while (std::cin >> symbol >> seconds >> open >> high >> low >> close) {
    if (bars.empty() || bars.back().instrument_.symbol_ != symbol) {
      atl::Instrument listed;
      listed.id_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, symbol};
      listed.type_ = atl::SecurityType::STOCK;
      listed.currency_ = atl::Currency::krw();
      listed.lot_size_ = atl::Decimal64(1, 0);
      listed.price_rule_ = atl::krx::equity_price_rule();
      atl::BarSeries series;
      series.instrument_ = listed.id_;
      series.interval_ = atl::BarInterval::ONE_DAY;
      series.stamp_ = atl::BarStamp::OPEN;
      series.currency_ = listed.currency_;
      instruments.push_back(std::move(listed));
      bars.push_back(std::move(series));
    }
    atl::Bar bar;
    bar.timestamp_ = TimePoint{std::chrono::seconds(seconds)};
    bar.open_ = atl::Decimal64::parse(open);
    bar.high_ = atl::Decimal64::parse(high);
    bar.low_ = atl::Decimal64::parse(low);
    bar.close_ = atl::Decimal64::parse(close);
    bar.volume_ = atl::Decimal64(1000, 0);
    bars.back().bars_.push_back(bar);
  }
  const auto day = std::chrono::hours(24);
  const auto last = bars.front().bars_.back().timestamp_ + day;

  atl::live::RunSettings settings;
  for (const auto& listed : instruments) {
    settings.universe_.push_back(listed.id_);
  }
  settings.limits_.permitted_phases_ = std::nullopt;
  settings.schedule_.tick_ = STEP;
  settings.schedule_.bars_ = STEP;
  settings.schedule_.holdings_ = STEP;
  settings.schedule_.working_orders_ = STEP;
  settings.schedule_.buying_power_ = STEP;

  atl::mock::MarketSettings start;
  start.cash_ = atl::Money{atl::Decimal64(100000000, 0), atl::Currency::krw()};
  start.start_ = bars.front().bars_.front().timestamp_ + day;
  start.fills_ =
    atl::backtest::NextBarFillModel(
      atl::backtest::CommissionModel::of(atl::Decimal64::parse("0.00015"), atl::Decimal64(0, 0)),
      atl::backtest::SlippageModel::of_ticks(1)
    )
      .with_sell_tax(atl::backtest::SellTax{atl::Decimal64::parse("0.002"), atl::Country::KR});
  atl::mock::Market market(std::move(bars), start, std::move(instruments));
  atl::BlockingSession<atl::mock::MockClient> session(
    std::make_shared<atl::mock::MockClient>(market), atl::mock::MockAccount{}
  );
  atl::runner::MemoryJournal journal;
  atl::runner::StopSource stop;
  const auto result = atl::live::trade(
    session, session, journal, Crossover{}, settings, stop, Clock(market, last + STEP, stop), [&market] {
      return market.working_orders().orders_.empty();
    }
  );
  if (result.end_ != atl::live::RunEnd::CLEAN) {
    std::cerr << result.detail_ << '\n';
    return 1;
  }
  for (const auto& order : market.order_history({}).orders_) {
    const auto& fill = order.execution_;
    if (order.status_ == atl::OrderStatus::FILLED) {
      std::cout
        << std::chrono::duration_cast<std::chrono::nanoseconds>(fill.filled_at_->time_since_epoch()).count() << ' '
        << order.instrument_.symbol_ << ' ' << (order.side_ == atl::OrderSide::BUY ? "buy" : "sell") << ' '
        << order.order_id_ << ' ' << fill.filled_quantity_.str() << ' ' << fill.average_filled_price_->str() << ' '
        << fill.commission_->amount_.str() << ' ' << fill.tax_->amount_.str() << '\n';
    }
  }
}
