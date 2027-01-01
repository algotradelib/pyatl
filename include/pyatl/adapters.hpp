#pragma once

#include <pyatl/package.hpp>

#include <nanobind/nanobind.h>

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pyatl {

/** The Python objects one run hands to every call. Owned by the caller, outlives the engine. */
struct Handlers : Package {
  std::unordered_map<std::string, atl::InstrumentId> ids; // `ctx` refers to it
  nb::object ctx_obj;
  Context* ctx;
  nb::object bar_obj;
  Bar* bar;
  std::vector<nb::object> slice_pool; // on_bars: one bar object per instrument, reused
  std::vector<Bar*> slice_ptrs;
  nb::object on_start, on_bar, on_bars, on_stop; // None when the class lacks it

  explicit Handlers(
    nb::handle strategy, std::unordered_map<std::string, atl::InstrumentId> symbols, atl::Currency currency
  )
  : ids(std::move(symbols)) {
    ctx_obj = nb::cast(Context(&ids, std::move(currency)));
    ctx = nb::inst_ptr<Context>(ctx_obj);
    bar_obj = nb::cast(Bar{});
    bar = nb::inst_ptr<Bar>(bar_obj);
    auto method = [&](const char* name) {
      return nb::hasattr(strategy, name) ? nb::object(strategy.attr(name)) : nb::none();
    };
    on_start = method("on_start");
    on_bar = method("on_bar");
    on_bars = method("on_bars");
    on_stop = method("on_stop");
  }

  Handlers(const Handlers&) = delete;
  Handlers& operator=(const Handlers&) = delete;

  /** @throws nb::type_error unless the strategy has one of `on_bar` and `on_bars`. */
  void check() const {
    if (on_bar.is_none() == on_bars.is_none()) {
      throw nb::type_error(
        takes_bar() ?
          "a strategy defines on_bar or on_bars, not both: on_bar receives each bar, "
          "on_bars every instrument's bar for a period at once" :
          "a strategy must define on_bar(ctx, bar) or on_bars(ctx, bars)"
      );
    }
  }

  bool takes_bar() const {
    return !on_bar.is_none();
  }
};

/** Binds the context for one call and unbinds it however the call ends. */
class Bound {
public:
  template <class Ctx>
  Bound(Handlers& h, Ctx& ctx) : h_(h) {
    h_.ctx->bind(ctx);
  }
  ~Bound() {
    h_.ctx->unbind();
  }
  Bound(const Bound&) = delete;
  Bound& operator=(const Bound&) = delete;

private:
  Handlers& h_;
};

struct LifecycleHandlers {
  Handlers* h;

  void check() const {
    h->check();
  }

  template <class Ctx>
  void on_start(Ctx& ctx) {
    call(h->on_start, ctx);
  }

  template <class Ctx>
  void on_stop(Ctx& ctx) {
    call(h->on_stop, ctx);
  }

private:
  template <class Ctx>
  void call(const nb::object& handler, Ctx& ctx) {
    if (handler.is_none()) {
      return;
    }
    Bound bound(*h, ctx);
    handler(h->ctx_obj);
  }
};

/** on_bar(ctx, bar): one call per bar. */
struct PyOnBar : LifecycleHandlers {
  static constexpr bool reads_bar_history = false;

  template <class Ctx>
  void on_bar(Ctx& ctx, const atl::strategy::BarEvent& event) {
    Bound bound(*h, ctx);
    h->bar->fill(event);
    h->on_bar(h->ctx_obj, h->bar_obj);
  }
};

/** on_bars(ctx, bars): one call per period end, every instrument's bar for it in a list. */
struct PyOnBars : LifecycleHandlers {
  static constexpr bool reads_bar_history = false;

  template <class Ctx>
  void on_bars(Ctx& ctx, const atl::strategy::BarSlice& slice) {
    Bound bound(*h, ctx);
    auto& pool = h->slice_pool;
    while (pool.size() < slice.bars_.size()) {
      pool.push_back(nb::cast(Bar{}));
      h->slice_ptrs.push_back(nb::inst_ptr<Bar>(pool.back()));
    }
    nb::list bars;
    for (std::size_t i = 0; i < slice.bars_.size(); ++i) {
      h->slice_ptrs[i]->fill(slice.bars_[i]);
      bars.append(pool[i]);
    }
    h->on_bars(h->ctx_obj, bars);
  }
};

} // namespace pyatl
