// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "seven_zip_budget.h"
#include "reader/document.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
thread_local reader::formats::SevenZipBudget *currentBudget{};

struct alignas(std::max_align_t) Allocation {
  reader::formats::SevenZipBudget *owner{};
  std::size_t bytes{};
};
} // namespace

namespace reader::formats {
SevenZipBudget::SevenZipBudget(std::size_t memoryLimit, std::uint64_t workLimit, std::stop_token stop)
    : memoryLimit_(memoryLimit), workLimit_(workLimit), stop_(stop), previous_(currentBudget) {
  currentBudget = this;
}

SevenZipBudget::~SevenZipBudget() {
  currentBudget = previous_;
}

void SevenZipBudget::check() const {
  if (cancelled_ || stop_.stop_requested()) {
    throw ReaderError(ErrorCode::IO_ERROR, "7z comic operation cancelled");
  }

  if (limited_) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "7z decoder memory or work exceeds the configured limit");
  }
}

bool SevenZipBudget::work(std::uint64_t bytes, bool consume) noexcept {
  if (stop_.stop_requested()) {
    cancelled_ = true;

    return false;
  }

  if (bytes > workLimit_ - std::min(work_, workLimit_)) {
    limited_ = true;

    return false;
  }

  if (consume) {
    work_ += bytes;
  }

  return true;
}

void *SevenZipBudget::allocate(std::size_t bytes) noexcept {
  if (!work(0, false)) {
    return nullptr;
  }

  if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(Allocation) ||
      bytes + sizeof(Allocation) > memoryLimit_ - std::min(memory_, memoryLimit_)) {
    limited_ = true;

    return nullptr;
  }

  const auto total = bytes + sizeof(Allocation);
  auto *allocation = static_cast<Allocation *>(std::malloc(total));

  if (!allocation) {
    return nullptr;
  }

  allocation->owner = this;
  allocation->bytes = total;
  memory_ += total;

  return allocation + 1;
}

void *SevenZipBudget::reallocate(void *memory, std::size_t bytes) noexcept {
  if (!memory) {
    return allocate(bytes);
  }

  if (!bytes) {
    release(memory);

    return nullptr;
  }

  auto *allocation = static_cast<Allocation *>(memory) - 1;

  if (allocation->owner != this || !work(0, false)) {
    limited_ = true;

    return nullptr;
  }

  const auto previous = allocation->bytes;

  if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(Allocation) ||
      bytes + sizeof(Allocation) > memoryLimit_ - (memory_ - previous)) {
    limited_ = true;

    return nullptr;
  }

  const auto total = bytes + sizeof(Allocation);
  auto *resized = static_cast<Allocation *>(std::realloc(allocation, total));

  if (!resized) {
    return nullptr;
  }

  resized->bytes = total;
  memory_ = memory_ - previous + total;

  return resized + 1;
}

void SevenZipBudget::release(void *memory) noexcept {
  if (!memory) {
    return;
  }

  auto *allocation = static_cast<Allocation *>(memory) - 1;

  allocation->owner->memory_ -= allocation->bytes;
  std::free(allocation);
}
} // namespace reader::formats

extern "C" void *readerSevenZipAllocate(std::size_t bytes) {
  return currentBudget ? currentBudget->allocate(bytes) : nullptr;
}

extern "C" void *readerSevenZipCalloc(std::size_t count, std::size_t bytes) {
  if (bytes != 0 && count > std::numeric_limits<std::size_t>::max() / bytes) {
    if (currentBudget) {
      currentBudget->allocate(std::numeric_limits<std::size_t>::max());
    }

    return nullptr;
  }

  const auto length = count * bytes;
  auto *memory = readerSevenZipAllocate(length);

  if (memory) {
    std::memset(memory, 0, length);
  }

  return memory;
}

extern "C" void *readerSevenZipReallocate(void *memory, std::size_t bytes) {
  return currentBudget ? currentBudget->reallocate(memory, bytes) : nullptr;
}

extern "C" void readerSevenZipFree(void *memory) {
  reader::formats::SevenZipBudget::release(memory);
}

extern "C" int readerSevenZipCheckWork(std::uint64_t bytes) {
  return currentBudget && currentBudget->work(bytes, false);
}

extern "C" int readerSevenZipUseWork(std::uint64_t bytes) {
  return currentBudget && currentBudget->work(bytes, true);
}
