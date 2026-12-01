// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

// Compile the private decoder into a test to inject C allocation failure without a production runtime hook.
#include <cstdlib>
#include <utility>

namespace reader_test {
inline thread_local bool failStbiMalloc{};

class StbiAllocationFailure {
public:
  StbiAllocationFailure() : previous_(std::exchange(failStbiMalloc, true)) {
  }

  ~StbiAllocationFailure() {
    failStbiMalloc = previous_;
  }

  StbiAllocationFailure(const StbiAllocationFailure &) = delete;
  StbiAllocationFailure &operator=(const StbiAllocationFailure &) = delete;

private:
  bool previous_{};
};

inline void *stbiAllocate(std::size_t bytes) noexcept {
  return failStbiMalloc ? nullptr : std::malloc(bytes);
}
} // namespace reader_test

#define READER_STBI_ALLOCATE reader_test::stbiAllocate
#include "../src/render/image.cpp"
#undef READER_STBI_ALLOCATE
