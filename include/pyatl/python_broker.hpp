// A broker written in Python: one compiled broker that calls the object's methods, and the run at it. POSIX only.
#pragma once

#include <pyatl/steps.hpp>

#include <algotradelib/adapter>
#include <algotradelib/broker>
#include <algotradelib/live>
#include <algotradelib/network>

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pyatl {

/** @brief The tag of a broker written in Python. */
struct PythonBroker {
  static constexpr std::string_view name = "python";
};

/** @brief A Python broker's account and configuration: the object holds both. */
struct PythonAccount {};

/** @brief A cancellation: the order's reference. */
struct PythonCancel {
  std::string reference;
};

namespace python {

template <class Enum, std::size_t N>
using Names = std::array<std::pair<std::string_view, Enum>, N>;

inline constexpr Names<atl::Country, 2> countries{{{"KR", atl::Country::KR}, {"US", atl::Country::US}}};
inline constexpr Names<atl::OrderSide, 2> sides{{{"buy", atl::OrderSide::BUY}, {"sell", atl::OrderSide::SELL}}};
inline constexpr Names<atl::OrderType, 3> types{
  {{"limit", atl::OrderType::LIMIT}, {"market", atl::OrderType::MARKET}, {"unknown", atl::OrderType::UNKNOWN}}
};
inline constexpr Names<atl::TimeInForce, 5> times_in_force{{
  {"day", atl::TimeInForce::DAY},
  {"ioc", atl::TimeInForce::IMMEDIATE_OR_CANCEL},
  {"fok", atl::TimeInForce::FILL_OR_KILL},
  {"gtc", atl::TimeInForce::GOOD_TILL_CANCELLED},
  {"unknown", atl::TimeInForce::UNKNOWN},
}};
inline constexpr Names<atl::OrderSession, 2> sessions{
  {{"regular", atl::OrderSession::REGULAR}, {"unknown", atl::OrderSession::UNKNOWN}}
};
inline constexpr Names<atl::OrderStatus, 6> statuses{{
  {"open", atl::OrderStatus::PENDING},
  {"partially_filled", atl::OrderStatus::PARTIAL_FILLED},
  {"filled", atl::OrderStatus::FILLED},
  {"canceled", atl::OrderStatus::CANCELED},
  {"rejected", atl::OrderStatus::REJECTED},
  {"unknown", atl::OrderStatus::UNKNOWN},
}};

/** @brief `value`'s name, or "" for one not in `names`. */
template <class Enum, std::size_t N>
std::string name_of(const Names<Enum, N>& names, Enum value) {
  for (const auto& [name, named] : names) {
    if (named == value) {
      return std::string(name);
    }
  }
  return "";
}

/** @throws std::invalid_argument naming `field` for a text not in `names`. */
template <class Enum, std::size_t N>
Enum value_of(const Names<Enum, N>& names, const std::string& text, const char* field) {
  std::string listed;
  for (const auto& [name, value] : names) {
    if (name == text) {
      return value;
    }
    listed += (listed.empty() ? "'" : ", '") + std::string(name) + "'";
  }
  throw std::invalid_argument(std::string(field) + " is " + listed + ", not '" + text + "'");
}

/** @brief `text` as "HH:MM" from midnight, or for an offset "+HH:MM" or "-HH:MM". @throws std::invalid_argument. */
inline std::chrono::minutes minutes_of(const std::string& text, bool offset, const char* field) {
  const std::size_t sign = offset && !text.empty() && (text[0] == '+' || text[0] == '-') ? 1 : 0;
  const auto digit = [&text, sign](std::size_t i) {
    return std::isdigit(static_cast<unsigned char>(text[sign + i])) != 0;
  };
  if (
    text.size() != sign + 5 || (offset && sign == 0) || text[sign + 2] != ':' || !digit(0) || !digit(1) || !digit(3) ||
    !digit(4)
  ) {
    throw std::invalid_argument(
      std::string(field) + " is " + (offset ? "\"+HH:MM\"" : "\"HH:MM\"") + ", not '" + text + "'"
    );
  }
  const int hours = std::stoi(text.substr(sign, 2)), minutes = std::stoi(text.substr(sign + 3, 2));
  if (minutes > 59 || hours * 60 + minutes > 24 * 60) {
    throw std::invalid_argument(std::string(field) + " is past 24:00: '" + text + "'");
  }
  return std::chrono::minutes((sign == 1 && text[0] == '-' ? -1 : 1) * (hours * 60 + minutes));
}

/** @brief The broker's `market`; its currency is a view of `currency`. @throws std::invalid_argument. */
inline atl::BrokerMarket market_of(nb::handle broker, std::string& currency) {
  const nb::object market = broker.attr("market");
  const auto field = [&market](const char* name) {
    return nb::cast<std::string>(market.attr(name));
  };
  const auto venue = atl::value_named(atl::all_venues, atl::venue_name, field("venue"));
  if (!venue) {
    throw std::invalid_argument(
      "market.venue is 'KRX', 'NXT', 'COMBINED' or 'unspecified', not '" + field("venue") + "'"
    );
  }
  currency = atl::Currency(field("currency")).str();
  atl::BrokerMarket stated{
    value_of(countries, field("country"), "market.country"), *venue, atl::Venue::UNSPECIFIED, currency
  };
  stated.open_ = minutes_of(field("open"), false, "market.open");
  stated.close_ = minutes_of(field("close"), false, "market.close");
  stated.utc_offset_ = minutes_of(field("utc_offset"), true, "market.utc_offset");
  if (stated.close_ <= stated.open_) {
    throw std::invalid_argument("market.open is before market.close");
  }
  return stated;
}

} // namespace python

/**
 * @brief A broker written in Python: calls the object's methods, taking the GIL for each, and converts their answers.
 *
 * `Refused` raised by a method is the broker's refusal; any other exception, and an answer that does not convert, is
 * `PROTOCOL` with `reached_broker_`: a failed read, or for a write an unknown outcome. A `KeyboardInterrupt` is that too,
 * and is kept in the run's `Failure`. After a `Refused` with `retry_after` no method is called until then.
 * @tparam WithBuyingPower Whether the object has `buying_power()`.
 */
template <bool WithBuyingPower>
class PyClient {
public:
  using Placed = atl::PlacedOrder<PythonBroker>;

  /**
   * @brief Looks up the object's methods; calls none. Use and destroy it with the GIL held, but for the calls below.
   * @param now The clock answers are stamped with.
   * @throws nb::type_error naming a missing method.
   */
  PyClient(nb::handle broker, const atl::BrokerMarket& market, std::function<TimePoint()> now)
  : country_(market.country_),
    venue_(market.venue_),
    currency_(std::string(market.currency_)),
    now_(std::move(now)),
    limiter_(atl::network::RateLimitBudget{1, 1, 0}) {
    const auto method = [&broker](const char* name) {
      if (!nb::hasattr(broker, name)) {
        throw nb::type_error(("the broker has no method " + std::string(name)).c_str());
      }
      return nb::object(broker.attr(name));
    };
    connect_ = method("connect");
    quote_ = method("quote");
    bars_ = method("bars");
    holdings_ = method("holdings");
    instrument_ = method("instrument");
    place_ = method("place");
    cancel_ = method("cancel");
    working_orders_ = method("working_orders");
    order_history_ = method("order_history");
    if constexpr (WithBuyingPower) {
      buying_power_ = method("buying_power");
    }
    const auto module = nb::module_::import_("pyatl._broker");
    order_ = module.attr("Order");
    refused_ = module.attr("Refused");
    series_ = nb::module_::import_("pyatl._backtest").attr("_series");
    decimal_ = nb::module_::import_("decimal").attr("Decimal");
    const auto dates = nb::module_::import_("datetime");
    date_ = dates.attr("date");
    datetime_ = dates.attr("datetime");
  }

  /** @brief Logs in to `env`. Call it with the GIL held. @return The account's number. @throws What it raises. */
  std::string connect(const std::string& env) {
    const nb::object account = connect_(env);
    if (!nb::isinstance<nb::str>(account) || nb::cast<std::string>(account).empty()) {
      throw std::invalid_argument("connect returns the account's number, a non-empty str");
    }
    return nb::cast<std::string>(account);
  }

  /** @brief Keeps a `KeyboardInterrupt` raised in a later call in `failure`, which must outlive those calls. */
  void keep_interrupts_in(Failure& failure) noexcept {
    failure_ = &failure;
  }

  const atl::network::RateLimitStats* stats() const noexcept {
    return &limiter_.stats();
  }

  atl::Result<atl::QuoteSnapshot> quote(const atl::InstrumentId& id) {
    return ask<atl::QuoteSnapshot>(
      "quote", quote_,
      [&](nb::handle answer) {
        atl::QuoteSnapshot quote;
        quote.instrument_ = id;
        quote.last_price_ = amount(answer.attr("price"), "price");
        quote.currency_ = currency_;
        quote.received_at_ = now_();
        return quote;
      },
      id.symbol_
    );
  }

  atl::Result<atl::BarSeries> bars(const atl::BarQuery& query) {
    const std::string interval(atl::bar_interval_name(query.interval_));
    return ask<atl::BarSeries>(
      "bars", bars_,
      [&](nb::handle answer) {
        auto series = nb::cast<Series>(series_(query.instrument_.symbol_, answer, interval, "open", 8));
        atl::BarSeries out;
        out.instrument_ = query.instrument_;
        out.interval_ = query.interval_;
        out.stamp_ = atl::BarStamp::OPEN;
        out.currency_ = currency_;
        const auto count = static_cast<std::size_t>(std::max(query.count_, 0));
        out.bars_.assign(series.bars.end() - std::min(count, series.bars.size()), series.bars.end());
        for (auto& bar : out.bars_) {
          if (bar.open_) {
            bar.open_ = atl::decimal_normalized(*bar.open_);
          }
          for (auto* value : {&bar.high_, &bar.low_, &bar.close_, &bar.volume_}) {
            *value = atl::decimal_normalized(*value);
          }
        }
        out.received_at_ = now_();
        return out;
      },
      query.instrument_.symbol_, interval, query.count_
    );
  }

  atl::Result<atl::HoldingsSnapshot> holdings() {
    return ask<atl::HoldingsSnapshot>("holdings", holdings_, [&](nb::handle answer) {
      atl::HoldingsSnapshot holdings;
      for (nb::handle row : answer) {
        atl::HoldingPosition position;
        position.instrument_ = id_of(row.attr("symbol"));
        position.quantity_ = amount(row.attr("quantity"), "quantity");
        position.sellable_quantity_ = optional_amount(row.attr("sellable"), "sellable");
        position.last_price_ = optional_amount(row.attr("price"), "price").value_or(atl::Decimal64(0, 0));
        holdings.positions_.push_back(std::move(position));
      }
      holdings.sellable_basis_.coverage_ = atl::SellableBasis::Coverage::WHOLE_HOLDING;
      holdings.sellable_basis_.resting_ = atl::SellableBasis::RestingTreatment::DEDUCT;
      holdings.received_at_ = now_();
      return holdings;
    });
  }

  atl::Result<atl::BuyingPower> buying_power(const atl::Currency& currency) {
    return ask<atl::BuyingPower>("buying_power", buying_power_, [&](nb::handle answer) {
      return atl::BuyingPower{atl::Money{amount(answer, "buying power"), currency}, now_()};
    });
  }

  atl::Result<atl::Instrument> instrument(const atl::InstrumentId& id) {
    return ask<atl::Instrument>(
      "instrument", instrument_,
      [&](nb::handle answer) {
        atl::Instrument out;
        out.id_ = id;
        out.name_ = id.symbol_;
        out.currency_ = currency_;
        out.lot_size_ = optional_amount(answer.attr("lot_size"), "lot_size");
        for (nb::handle band : answer.attr("ticks")) {
          out.price_rule_.bands_.push_back({amount(band[0], "ticks"), amount(band[1], "ticks")});
        }
        out.price_rule_.kind_ =
          out.price_rule_.bands_.empty() ? atl::PriceRule::Kind::UNCONSTRAINED : atl::PriceRule::Kind::STATED;
        out.price_rule_.source_ = "the broker's instrument()";
        return out;
      },
      id.symbol_
    );
  }

  atl::Result<Placed> place(const atl::OrderRequest& request) {
    nb::gil_scoped_acquire gil;
    nb::object order;
    try {
      order = order_(
        nb::arg("symbol") = request.instrument_.symbol_,
        nb::arg("side") = python::name_of(python::sides, request.side_),
        nb::arg("type") = python::name_of(python::types, request.type_),
        nb::arg("quantity") = decimal(request.quantity_),
        nb::arg("limit") = request.price_ ? decimal(*request.price_) : nb::none(),
        nb::arg("time_in_force") = python::name_of(python::times_in_force, request.time_in_force_),
        nb::arg("session") = python::name_of(python::sessions, request.session_)
      );
    } catch (nb::python_error& unbuilt) {
      auto unsent = unknown<Placed>("place", unbuilt);
      unsent.error().reached_broker_ = false;
      return unsent;
    } catch (const std::exception& unbuilt) {
      return error<Placed>(atl::ErrorCategory::INVALID_ARGUMENT, false, std::string("not sent: ") + unbuilt.what());
    }
    auto placed = ask<Placed>(
      "place", place_,
      [&](nb::handle answer) {
        if (!nb::isinstance<nb::str>(answer) || nb::cast<std::string>(answer).empty()) {
          throw std::invalid_argument("place returns the order's reference, a non-empty str");
        }
        return placed_as(nb::cast<std::string>(answer));
      },
      order
    );
    if (placed) {
      orders_[placed.value().ref_.primary_] = order;
    }
    return placed;
  }

  atl::Result<Placed> cancel(const PythonCancel& cancel) {
    nb::gil_scoped_acquire gil;
    const auto order = orders_.find(cancel.reference);
    if (order == orders_.end()) {
      return error<Placed>(
        atl::ErrorCategory::INVALID_ARGUMENT, false, "not sent: the order was not placed by this run"
      );
    }
    return ask<Placed>(
      "cancel", cancel_,
      [&](nb::handle answer) {
        if (!answer.is_none()) {
          throw std::invalid_argument("cancel returns None once the broker accepts it");
        }
        return placed_as(cancel.reference);
      },
      cancel.reference, order->second
    );
  }

  atl::Result<atl::WorkingOrders<PythonBroker>> working_orders() {
    return ask<atl::WorkingOrders<PythonBroker>>("working_orders", working_orders_, [&](nb::handle answer) {
      atl::WorkingOrders<PythonBroker> out;
      for (nb::handle row : answer) {
        atl::WorkingOrder<PythonBroker> listed;
        listed.order_ = order_of(row);
        listed.ref_.primary_ = listed.order_.order_id_;
        out.orders_.push_back(std::move(listed));
      }
      out.received_at_ = now_();
      return out;
    });
  }

  atl::Result<atl::OrderPage> order_history(const atl::Date& start, const atl::Date& end) {
    nb::gil_scoped_acquire gil;
    nb::object from, to;
    try {
      from = date_(start.year_, start.month_, start.day_);
      to = date_(end.year_, end.month_, end.day_);
    } catch (nb::python_error& unbuilt) {
      return unknown<atl::OrderPage>("order_history", unbuilt);
    }
    return ask<atl::OrderPage>(
      "order_history", order_history_,
      [&](nb::handle answer) {
        atl::OrderPage out;
        for (nb::handle row : answer) {
          out.orders_.push_back(order_of(row));
        }
        out.received_at_ = now_();
        return out;
      },
      from, to
    );
  }

private:
  /** Calls `method(args...)` and `convert` on its answer, with the GIL; holds after a rate refusal. */
  template <class T, class Convert, class... Args>
  atl::Result<T> ask(const char* what, const nb::object& method, Convert convert, const Args&... args) {
    nb::gil_scoped_acquire gil;
    if (
      limiter_.delay_until(atl::network::RateLimitGroup::TRADING) > atl::network::RateLimitController::Duration::zero()
    ) {
      return error<T>(
        atl::ErrorCategory::RATE_LIMIT, false, std::string(what) + " not called: the broker asked to wait"
      );
    }
    nb::object answer;
    try {
      answer = method(args...);
    } catch (nb::python_error& raised) {
      if (raised.matches(refused_)) {
        try {
          return atl::Result<T>(refusal(raised.value()));
        } catch (nb::python_error& unreadable) {
          return unknown<T>(what, unreadable);
        } catch (const std::exception&) {
        }
      }
      return unknown<T>(what, raised);
    } catch (const std::exception& raised) {
      return error<T>(atl::ErrorCategory::PROTOCOL, true, std::string(what) + ": " + raised.what());
    }
    try {
      return atl::Result<T>(convert(answer));
    } catch (nb::python_error& raised) {
      return unknown<T>(what, raised);
    } catch (const std::exception& unreadable) {
      return error<T>(atl::ErrorCategory::PROTOCOL, true, std::string(what) + "'s answer: " + unreadable.what());
    }
  }

  template <class T>
  static atl::Result<T> error(atl::ErrorCategory category, bool reached, std::string message) {
    atl::BrokerError error;
    error.category_ = category;
    error.reached_broker_ = reached;
    error.message_ = std::move(message);
    return atl::Result<T>(std::move(error));
  }

  /** `PROTOCOL` for what `raised` says; a `KeyboardInterrupt` goes on to the run, or up before it. */
  template <class T>
  atl::Result<T> unknown(const char* what, nb::python_error& raised) {
    std::string text = what;
    try {
      text += " raised " + nb::cast<std::string>(raised.type().attr("__name__"));
      const auto message = nb::cast<std::string>(nb::str(raised.value()));
      text += message.empty() ? "" : ": " + message;
    } catch (const std::exception&) {
    }
    if (!raised.matches(PyExc_Exception)) {
      if (failure_ == nullptr) {
        throw std::move(raised);
      }
      failure_->keep(std::move(raised));
    }
    return error<T>(atl::ErrorCategory::PROTOCOL, true, std::move(text));
  }

  atl::BrokerError refusal(nb::handle refused) {
    atl::BrokerError error;
    error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
    error.broker_code_ = nb::cast<std::string>(nb::str(refused.attr("code")));
    error.message_ = nb::cast<std::string>(nb::str(refused.attr("message")));
    if (const nb::object wait = refused.attr("retry_after"); !wait.is_none()) {
      const auto seconds = nb::cast<double>(wait);
      if (!(seconds >= 0 && seconds <= 86400)) {
        throw std::invalid_argument("retry_after is 0 to 86400 seconds");
      }
      error.category_ = atl::ErrorCategory::RATE_LIMIT;
      error.retry_after_ = std::chrono::seconds(static_cast<long long>(std::ceil(seconds)));
      atl::adapter::apply_rate_limit_refusal(&limiter_, error);
    }
    return error;
  }

  Placed placed_as(const std::string& reference) const {
    Placed placed;
    placed.ack_.order_id_ = reference;
    placed.ack_.accepted_at_ = now_();
    placed.ref_.primary_ = reference;
    return placed;
  }

  atl::InstrumentId id_of(nb::handle symbol) const {
    return atl::InstrumentId{country_, venue_, text(symbol, "symbol")};
  }

  static std::string text(nb::handle value, const char* field) {
    if (!nb::isinstance<nb::str>(value)) {
      throw std::invalid_argument(std::string(field) + " is a str");
    }
    return nb::cast<std::string>(value);
  }

  atl::Decimal64 amount(nb::handle value, const char* field) const {
    if (PyLong_Check(value.ptr()) && !PyBool_Check(value.ptr())) {
      return atl::Decimal64::parse(nb::cast<std::string>(nb::str(value)));
    }
    if (!nb::isinstance(value, decimal_)) {
      throw std::invalid_argument(std::string(field) + " is a Decimal or an int");
    }
    return atl::Decimal64::parse(nb::cast<std::string>(nb::str("{:f}").attr("format")(value)));
  }

  std::optional<atl::Decimal64> optional_amount(nb::handle value, const char* field) const {
    return value.is_none() ? std::nullopt : std::optional(amount(value, field));
  }

  nb::object decimal(const atl::Decimal64& value) const {
    return decimal_(value.str());
  }

  TimePoint time_of(nb::handle value) const {
    if (!nb::isinstance(value, datetime_) || value.attr("utcoffset")().is_none()) {
      throw std::invalid_argument("ordered_at is a timezone-aware datetime");
    }
    const auto micros = std::llround(nb::cast<double>(value.attr("timestamp")()) * 1e6);
    return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::microseconds(micros))};
  }

  atl::OrderSnapshot order_of(nb::handle row) const {
    atl::OrderSnapshot order;
    order.order_id_ = text(row.attr("reference"), "reference");
    if (order.order_id_.empty()) {
      throw std::invalid_argument("reference is a non-empty str");
    }
    order.instrument_ = id_of(row.attr("symbol"));
    order.side_ = python::value_of(python::sides, text(row.attr("side"), "side"), "side");
    order.type_ = python::value_of(python::types, text(row.attr("type"), "type"), "type");
    order.time_in_force_ =
      python::value_of(python::times_in_force, text(row.attr("time_in_force"), "time_in_force"), "time_in_force");
    order.session_ = python::value_of(python::sessions, text(row.attr("session"), "session"), "session");
    order.status_ = python::value_of(python::statuses, text(row.attr("status"), "status"), "status");
    order.quantity_ = amount(row.attr("quantity"), "quantity");
    order.price_ = optional_amount(row.attr("limit"), "limit");
    order.currency_ = currency_;
    order.ordered_at_ = time_of(row.attr("ordered_at"));
    order.execution_.filled_quantity_ = amount(row.attr("filled"), "filled");
    order.execution_.average_filled_price_ = optional_amount(row.attr("average_price"), "average_price");
    return order;
  }

  atl::Country country_;
  atl::Venue venue_;
  atl::Currency currency_;
  std::function<TimePoint()> now_;
  atl::network::RateLimitController limiter_;
  Failure* failure_{nullptr};
  nb::object connect_, quote_, bars_, holdings_, instrument_, place_, cancel_, working_orders_, order_history_,
    buying_power_;
  nb::object order_, refused_, series_, decimal_, date_, datetime_;
  std::map<std::string, nb::object> orders_; // placed, by reference: what `cancel` is given
};

} // namespace pyatl

namespace algotradelib {

/**
 * @brief A broker written in Python, one profile for all: blocking; it takes orders and lists the open ones; reference
 *   data; holdings, whose sellable figure covers the whole holding; buying power where `WithBuyingPower`; a history
 *   asked by dates, whole. No calendar (the run proves the day, `live::TradedToday`), account listing, client order id,
 *   trigger price, notional order, order by id, partial cancel, replacement, depth, price limits, trade prints, batch
 *   prices or commission schedule.
 */
template <bool WithBuyingPower>
struct BrokerTraits<pyatl::PyClient<WithBuyingPower>> {
  using Client = pyatl::PyClient<WithBuyingPower>;
  using Config = pyatl::PythonAccount;
  using Account = pyatl::PythonAccount;
  using BrokerTag = pyatl::PythonBroker;
  using PlaceAck = PlacedOrder<pyatl::PythonBroker>;
  using Amendment = pyatl::PythonCancel;
  using HistoryQuery = OrderHistoryQuery;
  using WorkingOrdersResult = WorkingOrders<pyatl::PythonBroker>;

  static constexpr std::string_view name = pyatl::PythonBroker::name;
  static constexpr bool blocking = true;
  static constexpr bool data_only = false;
  static constexpr bool has_account_discovery = false;
  static constexpr bool has_client_order_id = false;
  static constexpr bool has_working_orders = true;
  static constexpr bool has_amendable_quantity = false;
  static constexpr bool working_orders_state_terminal = false;
  static constexpr bool has_trigger_price = false;
  static constexpr bool has_notional_order = false;
  static constexpr bool has_order_by_id = false;
  static constexpr bool has_partial_cancel = false;
  static constexpr bool history_requires_range = true;
  static constexpr bool has_history_cursor = false;
  static constexpr bool has_history_limit = false;
  static constexpr bool has_history_symbol_filter = false;
  static constexpr bool history_requires_symbol = false;
  static constexpr bool has_depth = false;
  static constexpr bool has_price_limits = false;
  static constexpr bool has_trade_prints = false;
  static constexpr bool has_batch_prices = false;
  static constexpr bool has_buying_power = WithBuyingPower;
  static constexpr bool has_buying_power_quantity = false;
  static constexpr SellableSource sellable_source = SellableSource::HOLDINGS;
  static constexpr bool has_commission_schedule = false;
  static constexpr bool has_reference_data = true;
  static constexpr bool has_batch_reference_data = false;
  static constexpr bool has_calendar = false;
  static constexpr bool has_calendar_range = false;
  static constexpr bool has_calendar_sessions = false;

  static constexpr bool supports_interval(BarInterval interval) {
    return bar_interval_length(interval).has_value() || interval == BarInterval::ONE_DAY;
  }

  static std::optional<BrokerError> validate_bars(const BarQuery& query) {
    if (supports_interval(query.interval_)) {
      return std::nullopt;
    }
    return adapter::local_refusal("unsupported_interval", "a Python broker gives minute to daily bars");
  }

  static std::optional<BrokerError> validate_place(const OrderRequest& order) {
    const bool named = (order.type_ == OrderType::LIMIT || order.type_ == OrderType::MARKET) &&
      !pyatl::python::name_of(pyatl::python::times_in_force, order.time_in_force_).empty() &&
      order.time_in_force_ != TimeInForce::UNKNOWN && order.session_ == OrderSession::REGULAR;
    if (named && !order.client_order_id_) {
      return std::nullopt;
    }
    return adapter::local_refusal(
      "order_unsupported", "a Python broker takes limit and market orders in the regular session, without a client id"
    );
  }

  static Result<PlaceAck> normalize_place(Result<PlaceAck> raw) {
    return raw;
  }

  static Result<WorkingOrdersResult> normalize_working_orders(Result<WorkingOrdersResult> raw) {
    return raw;
  }

  static Result<Amendment> to_replacement(const OrderRef<pyatl::PythonBroker>&, const AmendInstruction&) {
    return Result<Amendment>(adapter::local_refusal("replace_unsupported", "a Python broker cancels and places"));
  }

  static Result<Amendment> to_cancellation(
    const OrderRef<pyatl::PythonBroker>& ref, const AmendInstruction& instruction
  ) {
    if (!instruction.all_remaining_) {
      return Result<Amendment>(
        adapter::local_refusal("partial_cancel_unsupported", "a Python broker cancels the whole remainder only")
      );
    }
    return Result<Amendment>(Amendment{ref.primary_});
  }

  static Result<HistoryQuery> to_history_query(const Account&, const OrderHistoryQuery& query) {
    if (!query.from_ || !query.to_ || query.symbol_ || query.limit_ || query.cursor_) {
      return Result<HistoryQuery>(
        adapter::local_refusal("history_query_unsupported", "a Python broker's history takes two dates alone")
      );
    }
    return Result<HistoryQuery>(query);
  }

  static const network::RateLimitStats* rate_limit_stats(const Client& client) {
    return client.stats();
  }

  static Result<QuoteSnapshot> quote(Client& client, InstrumentId instrument) {
    return client.quote(instrument);
  }

  static Result<Instrument> instrument(Client& client, InstrumentId instrument) {
    return client.instrument(instrument);
  }

  static Result<BarSeries> bars(Client& client, BarQuery query) {
    return client.bars(query);
  }

  static Result<HoldingsSnapshot> holdings(Client& client, const Account&) {
    return client.holdings();
  }

  static Result<BuyingPower> buying_power(Client& client, const Account&, Currency currency) {
    return client.buying_power(currency);
  }

  static Result<PlaceAck> place_order(Client& client, const Account&, OrderRequest order) {
    return client.place(order);
  }

  static Result<PlaceAck> replace_order(Client&, const Account&, Amendment) {
    return Result<PlaceAck>(adapter::local_refusal("replace_unsupported", "a Python broker cancels and places"));
  }

  static Result<PlaceAck> cancel_order(Client& client, const Account&, Amendment amendment) {
    return client.cancel(amendment);
  }

  static Result<WorkingOrdersResult> working_orders(Client& client, const Account&) {
    return client.working_orders();
  }

  static Result<OrderPage> order_history(Client& client, const Account&, HistoryQuery query) {
    return client.order_history(*query.from_, *query.to_);
  }
};

} // namespace algotradelib

namespace pyatl {

/** @brief `trade_python` with the variant `WithBuyingPower`. */
template <bool WithBuyingPower>
TradeResult trade_python_as(nb::handle strategy, nb::handle broker, const BrokerRun& asked, const RunTime& time) {
  using Client = PyClient<WithBuyingPower>;
  using Session = atl::BlockingSession<Client>;
  const auto name = nb::cast<std::string>(broker.attr("name"));
  const auto plain = [](unsigned char letter) {
    return std::isalnum(letter) != 0 || letter == '-' || letter == '_';
  };
  if (name.empty() || !std::all_of(name.begin(), name.end(), plain)) {
    throw std::invalid_argument("the broker's name is letters, digits, '-' and '_', not '" + name + "'");
  }
  std::string currency;
  const auto market = python::market_of(broker, currency);
  std::vector<atl::BarInterval> intervals;
  for (nb::handle interval : broker.attr("intervals")) {
    intervals.push_back(parse_interval(nb::cast<std::string>(interval)));
  }
  if (std::find(intervals.begin(), intervals.end(), atl::BarInterval::ONE_DAY) == intervals.end()) {
    throw std::invalid_argument(name + ".intervals has no '1d': the run proves the market day with the daily bar");
  }
  const bool unique = nb::cast<bool>(nb::getattr(broker, "unique_order_references", nb::bool_(false)));
  const auto client = std::make_shared<Client>(broker, market, time.now);
  const auto env = asked.env.value_or("demo");
  if (env != "demo" && env != "real") {
    throw std::invalid_argument("env is 'demo' or 'real', not '" + env + "'");
  }
  auto run = broker_settings(asked, name, market, WithBuyingPower, [&intervals](atl::BarInterval interval) {
    return std::find(intervals.begin(), intervals.end(), interval) != intervals.end();
  });
  run.schedule_.calendar_ = std::chrono::minutes(1);

  const RunLock lock(lock_folder_of(asked), name + "-" + env);
  const auto account = client->connect(env);
  const auto scope = atl::network::token_identity(name, env, account);
  if (scope.empty()) {
    throw std::runtime_error("OpenSSL could not compute the journal's digest");
  }
  Session session(client, PythonAccount{});
  atl::live::TradedToday<Session> market_data(session, market.country_, run.window_, run.universe_, time.now);
  PySys_FormatStderr("pyatl: trading at %s (%s), journal %s\n", name.c_str(), env.c_str(), asked.journal.c_str());
  atl::live::StartBudget budget;
  return run_steps(
    strategy, session, market_data, asked.journal, scope, run, asked.warmup, RunFacts{unique, market.utc_offset_},
    asked.amount("limit_offset"),
    [&](Failure& failure) {
      client->keep_interrupts_in(failure);
      return broker_clock(failure, time);
    },
    budget, budget
  );
}

/**
 * @brief Trades at a broker written in Python until a stop. **This places orders.** Call it with the GIL held.
 * @throws Before `connect`, for a missing method, an unknown `env` or a bad attribute; what `connect` raises.
 */
inline TradeResult trade_python(
  nb::handle strategy, nb::handle broker, const BrokerRun& asked, const RunTime& time = {}
) {
  return nb::hasattr(broker, "buying_power") ?
    trade_python_as<true>(strategy, broker, asked, time) :
    trade_python_as<false>(strategy, broker, asked, time);
}

} // namespace pyatl
