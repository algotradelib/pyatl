// What a Python strategy sees: a bar of plain numbers and a context. Both are created once per run and
// refilled on every call (a new object per call costs more than the call itself).
#pragma once

#include <pyatl/series.hpp>

#include <algotradelib/analytics>
#include <algotradelib/strategy>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pyatl {

namespace atl = algotradelib;

inline std::int64_t to_ns(std::chrono::system_clock::time_point at) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}

inline double to_double(const atl::Decimal64& value) {
  return atl::analytics::to_scalar(value);
}

/** One bar as doubles. `time` is the period end, ns since the epoch (UTC). */
struct Bar {
  std::string symbol;
  std::int64_t time{0};
  double open{NAN}, high{0}, low{0}, close{0}, volume{0};

  void fill(const atl::strategy::BarEvent& event) {
    if (symbol != event.instrument_.symbol_) {
      symbol = event.instrument_.symbol_;
    }
    time = to_ns(event.period_end_);
    open = event.bar_.open_ ? to_double(*event.bar_.open_) : NAN;
    high = to_double(event.bar_.high_);
    low = to_double(event.bar_.low_);
    close = to_double(event.bar_.close_);
    volume = to_double(event.bar_.volume_);
  }
};

/** @brief None: a backtest keeps pyatl's grid. */
template <class Ctx>
const atl::Instrument* broker_instrument(const Ctx&, const atl::InstrumentId&) {
  return nullptr;
}

/**
 * The running `Context<Tag>`, whose type is a template parameter of every handler, erased behind function
 * pointers that `bind` sets. Valid only during a handler call; outside one every method raises.
 */
class Context {
public:
  explicit Context(const std::unordered_map<std::string, atl::InstrumentId>* ids, atl::Currency currency)
  : ids_(ids), currency_(std::move(currency)) {}

  template <class Ctx>
  void bind(Ctx& ctx) {
    ctx_ = &ctx;
    submit_ = [](void* p, const atl::InstrumentId& id, std::int64_t quantity) {
      atl::strategy::TargetPosition target;
      target.instrument_ = id;
      target.target_quantity_ = atl::Decimal64(quantity, 0);
      target.tag_ = "pyatl";
      static_cast<Ctx*>(p)->submit(std::move(target));
    };
    order_ = [](void* p, atl::strategy::OrderIntent intent) {
      static_cast<Ctx*>(p)->submit(std::move(intent));
    };
    position_ = [](void* p, const atl::InstrumentId& id) {
      return static_cast<Ctx*>(p)->portfolio().net_quantity_of(id);
    };
    cash_ = [](void* p, const atl::Currency& currency) {
      return static_cast<Ctx*>(p)->portfolio().cash_in(currency);
    };
    instrument_ = [](void* p, const atl::InstrumentId& id) {
      return broker_instrument(*static_cast<Ctx*>(p), id);
    };
    now_ = to_ns(ctx.now());
  }

  void unbind() noexcept {
    ctx_ = nullptr;
    targeted_.clear();
    ordered_.clear();
  }

  std::int64_t now() const {
    require_bound();
    return now_;
  }

  /** Asks the runner to hold `quantity` of `symbol`; it sends what the difference needs. */
  void target(const std::string& symbol, std::int64_t quantity) {
    require_bound();
    const auto& id = id_of(symbol);
    refuse_mixed(ordered_, id);
    targeted_.push_back(&id);
    submit_(ctx_, id, quantity);
  }

  /**
   * @brief Submits one day order: at the market, or at `limit` put on the instrument's grid (a buy down, a sell up).
   * @throws std::invalid_argument before anything is recorded.
   */
  void order(atl::OrderSide side, const std::string& symbol, std::int64_t quantity, std::optional<double> limit) {
    require_bound();
    const auto& id = id_of(symbol);
    if (quantity <= 0) {
      throw std::invalid_argument("quantity is above 0");
    }
    const auto size = atl::strategy::SizeSpec::quantity(atl::Decimal64(quantity, 0));
    auto intent = limit ?
      atl::strategy::OrderIntent::limit(id, side, size, limit_price(*limit, side, instrument_(ctx_, id))) :
      atl::strategy::OrderIntent::market(id, side, size);
    refuse_mixed(targeted_, id);
    ordered_.push_back(&id);
    order_(ctx_, intent.with_tag("pyatl"));
  }

  /** The net quantity held. Raises if the snapshot's sum overflowed (never read that as flat). */
  double position(const std::string& symbol) const {
    require_bound();
    const auto held = position_(ctx_, id_of(symbol));
    if (!held) {
      throw std::overflow_error("the position of " + symbol + " overflowed");
    }
    return to_double(*held);
  }

  /** Cash in the replay's currency, or None if none is recorded. */
  std::optional<double> cash() const {
    require_bound();
    const auto amount = cash_(ctx_, currency_);
    if (!amount) {
      return std::nullopt;
    }
    return to_double(*amount);
  }

private:
  void require_bound() const {
    if (ctx_ == nullptr) {
      throw std::logic_error("ctx is valid only inside a strategy handler");
    }
  }

  const atl::InstrumentId& id_of(const std::string& symbol) const {
    const auto found = ids_->find(symbol);
    if (found == ids_->end()) {
      throw std::invalid_argument("unknown symbol: " + symbol);
    }
    return found->second;
  }

  /** @param instrument The run's reference data, or null for pyatl's market. */
  static atl::strategy::Price limit_price(double limit, atl::OrderSide side, const atl::Instrument* instrument) {
    if (!std::isfinite(limit) || limit <= 0) {
      throw std::invalid_argument("limit is a finite price above 0");
    }
    const auto& rule = instrument != nullptr ? instrument->price_rule_ : market::price_rule();
    // A grid without bands takes 8 places, as atls's free prices.
    std::uint8_t scale = instrument != nullptr && rule.bands_.empty() ? 8 : market::price_scale;
    for (std::size_t i = 0; instrument != nullptr && i < rule.bands_.size(); ++i) {
      const auto& band = rule.bands_[i];
      scale =
        std::max({scale, atl::decimal_normalized(band.from_).scale(), atl::decimal_normalized(band.tick_).scale()});
    }
    const auto rounded =
      rule.grid_known() ? atl::analytics::round_scalar_to_tick(limit, rule, side, scale) : std::nullopt;
    const auto price = rounded ? atl::strategy::Price::checked(*rounded, rule) : std::nullopt;
    if (!price || price->value().coefficient() <= 0) {
      throw std::invalid_argument("limit is not a price above 0 on the tick grid");
    }
    return *price;
  }

  static void refuse_mixed(const std::vector<const atl::InstrumentId*>& stated, const atl::InstrumentId& id) {
    if (std::find(stated.begin(), stated.end(), &id) != stated.end()) {
      throw std::invalid_argument(id.symbol_ + " has both a target and a buy or sell in this call");
    }
  }

  const std::unordered_map<std::string, atl::InstrumentId>* ids_;
  atl::Currency currency_;
  void* ctx_{nullptr};
  // The symbols this call has stated, each by its address in `ids_`.
  std::vector<const atl::InstrumentId*> targeted_, ordered_;
  void (*submit_)(void*, const atl::InstrumentId&, std::int64_t){nullptr};
  void (*order_)(void*, atl::strategy::OrderIntent){nullptr};
  std::optional<atl::Decimal64> (*position_)(void*, const atl::InstrumentId&){nullptr};
  std::optional<atl::Decimal64> (*cash_)(void*, const atl::Currency&){nullptr};
  const atl::Instrument* (*instrument_)(void*, const atl::InstrumentId&){nullptr};
  std::int64_t now_{0};
};

} // namespace pyatl
