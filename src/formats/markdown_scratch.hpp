// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "parse_budget.hpp"
#include <memory_resource>

namespace reader::formats::markdown {
// Bound live syntax storage in one phase, including peaks during reallocation.
class Scratch final : public std::pmr::memory_resource {
public:
  explicit Scratch(std::size_t bytes) : available(bytes) {
  }

  // The block parser shares a cumulative budget with its other containers.
  // This mode charges every allocation once, including replaced buffers.
  explicit Scratch(ParseBudget &budget) : cumulative(&budget) {
  }

private:
  std::size_t available{};
  ParseBudget *cumulative{};

  void *do_allocate(std::size_t bytes, std::size_t alignment) override {
    if (cumulative) {
      cumulative->charge(bytes);

      return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    if (bytes > available) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown temporary storage exceeds the configured limit");
    }

    auto *result = std::pmr::new_delete_resource()->allocate(bytes, alignment);
    available -= bytes;

    return result;
  }

  void do_deallocate(void *p, std::size_t bytes, std::size_t alignment) override {
    std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
    if (!cumulative) {
      available += bytes;
    }
  }

  bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override {
    return this == &other;
  }
};
} // namespace reader::formats::markdown
