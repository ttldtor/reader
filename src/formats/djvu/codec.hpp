// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <span>
#include <stop_token>
#include <type_traits>
#include <vector>

namespace reader::djvu {
using Bytes = std::span<const std::uint8_t>;

[[noreturn]] inline void invalid(const char *message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, message);
}

class MemoryBudget final : public std::pmr::memory_resource {
public:
  explicit MemoryBudget(std::size_t limit) : limit_(limit) {
  }

  MemoryBudget(const MemoryBudget &) = delete;
  MemoryBudget &operator=(const MemoryBudget &) = delete;

  std::size_t used() const noexcept {
    return used_;
  }

  std::size_t peak() const noexcept {
    return peak_;
  }

  void *allocateBookkeeping(std::size_t bytes, std::size_t alignment) {
    auto *result = std::pmr::new_delete_resource()->allocate(bytes, alignment);
    used_ += bytes;
    peak_ = std::max(peak_, used_);
    return result;
  }

  void deallocateBookkeeping(void *pointer, std::size_t bytes, std::size_t alignment) noexcept {
    std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    used_ -= bytes;
  }

private:
  void *do_allocate(std::size_t bytes, std::size_t alignment) override {
    if (bytes > limit_ - storageUsed_) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DjVu decoder allocation limit exceeded");
    }

    auto *result = std::pmr::new_delete_resource()->allocate(bytes, alignment);

    storageUsed_ += bytes;
    used_ += bytes;
    peak_ = std::max(peak_, used_);

    return result;
  }

  void do_deallocate(void *pointer, std::size_t bytes, std::size_t alignment) override {
    std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    storageUsed_ -= bytes;
    used_ -= bytes;
  }

  bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override {
    return this == &other;
  }

  std::size_t limit_{};
  std::size_t storageUsed_{};
  std::size_t used_{};
  std::size_t peak_{};
};

// A rebound allocator handles STL bookkeeping separately. MSVC debug vectors
// allocate their proxy inside a noexcept constructor, so a configured data limit
// must not throw there. Element storage remains strictly budgeted; all live
// allocations, including bookkeeping, are counted by used() and peak().
template <class T, class Storage = T> class DecoderAllocator {
public:
  using value_type = T;
  using propagate_on_container_move_assignment = std::false_type;
  using propagate_on_container_swap = std::false_type;
  using is_always_equal = std::false_type;

  template <class U> struct rebind {
    using other = DecoderAllocator<U, Storage>;
  };

  DecoderAllocator(MemoryBudget *memory) noexcept : memory_(memory) {
  }

  template <class U> DecoderAllocator(const DecoderAllocator<U, Storage> &other) noexcept : memory_(other.memory()) {
  }

  T *allocate(std::size_t count) {
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      throw std::bad_array_new_length();
    }

    const auto bytes = count * sizeof(T);

    if constexpr (std::is_same_v<T, Storage>) {
      return static_cast<T *>(memory_->allocate(bytes, alignof(T)));
    } else {
      return static_cast<T *>(memory_->allocateBookkeeping(bytes, alignof(T)));
    }
  }

  void deallocate(T *pointer, std::size_t count) noexcept {
    if constexpr (std::is_same_v<T, Storage>) {
      memory_->deallocate(pointer, count * sizeof(T), alignof(T));
    } else {
      memory_->deallocateBookkeeping(pointer, count * sizeof(T), alignof(T));
    }
  }

  MemoryBudget *memory() const noexcept {
    return memory_;
  }

  template <class U> bool operator==(const DecoderAllocator<U, Storage> &other) const noexcept {
    return memory_ == other.memory();
  }

private:
  MemoryBudget *memory_;
};

template <class T> using Vector = std::vector<T, DecoderAllocator<T>>;

struct Context {
  std::stop_token stop;
  MemoryBudget memory;
  std::size_t workLeft;
  std::size_t maxPixels;

  Context(std::stop_token token, std::size_t bytes, std::size_t work, std::size_t pixels)
      : stop(token), memory(bytes), workLeft(work), maxPixels(pixels) {
  }

  void step(std::size_t count = 1) {
    if (stop.stop_requested()) {
      throw ReaderError(ErrorCode::IO_ERROR, "DjVu decoding cancelled");
    }

    if (count > workLeft) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DjVu decoder work limit exceeded");
    }

    workLeft -= count;
  }

  void checkPixels(std::size_t width, std::size_t height) const {
    if (!width || !height || width > maxPixels / height) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DjVu source dimensions exceed the decoder pixel limit");
    }
  }
};

struct Raster {
  std::uint32_t width{};
  std::uint32_t height{};
  Vector<std::uint8_t> rgb;

  explicit Raster(MemoryBudget *memory) : rgb(memory) {
  }
};

Vector<std::uint8_t> decodeBzz(Bytes input, Context &context, std::size_t maxOutput);
Raster decodeIw44(std::span<const Bytes> chunks, Context &context, unsigned subsample = 1);
} // namespace reader::djvu
