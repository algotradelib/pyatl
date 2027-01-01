#pragma once

#include <pyatl/adapters.hpp>

#include <nanobind/nanobind.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pyatl {

using Replay = atl::bindings::Replay<Handlers>;

/** Makes a replay of a Python strategy at `self`. */
inline void make_replay(
  Replay* self, nb::handle strategy, const std::vector<std::string>& symbols, const Settings& settings,
  const std::string& interval, const std::string& stamp
) {
  auto handlers = std::make_unique<Handlers>(strategy, ids_of(settings, symbols), currency_of(settings));
  auto* h = handlers.get();
  if (h->takes_bar()) {
    new (self) Replay(PyOnBar{{h}}, std::move(handlers), symbols, settings, interval, stamp);
  } else {
    new (self) Replay(PyOnBars{{h}}, std::move(handlers), symbols, settings, interval, stamp);
  }
}

/** Calls `visit` on every Python object the replay keeps (for the garbage collector). */
template <class Visit>
int traverse(const Replay& replay, Visit visit) {
  const auto* handlers = replay.package();
  if (handlers == nullptr) {
    return 0;
  }
  for (
    const auto* object :
    {&handlers->ctx_obj, &handlers->bar_obj, &handlers->on_start, &handlers->on_bar, &handlers->on_bars,
      &handlers->on_stop}
  ) {
    if (const int status = visit(object->ptr())) {
      return status;
    }
  }
  for (const auto& object : handlers->slice_pool) {
    if (const int status = visit(object.ptr())) {
      return status;
    }
  }
  return 0;
}

} // namespace pyatl
