#pragma once

#include <nanobind/nanobind.h>
#include <nanobind/ndarray.h>

#include <utility>
#include <vector>

namespace pyatl {

/** A NumPy array that owns `values`. */
template <class T>
nanobind::ndarray<nanobind::numpy, T, nanobind::ndim<1>> array(std::vector<T> values) {
  auto* owned = new std::vector<T>(std::move(values));
  nanobind::capsule owner(owned, [](void* p) noexcept {
    delete static_cast<std::vector<T>*>(p);
  });
  return {owned->data(), {owned->size()}, owner};
}

} // namespace pyatl
