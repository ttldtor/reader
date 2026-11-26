// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *readerSevenZipAllocate(size_t bytes);
void *readerSevenZipCalloc(size_t count, size_t bytes);
void *readerSevenZipReallocate(void *memory, size_t bytes);
void readerSevenZipFree(void *memory);
int readerSevenZipCheckWork(uint64_t bytes);
int readerSevenZipUseWork(uint64_t bytes);

#ifdef __cplusplus
}

#  include <cstddef>
#  include <cstdint>
#  include <stop_token>

namespace reader::formats {
/** @brief Thread-bound allocation/work admission, alive until every decoder allocation is freed.
 * No state or allocation escapes the synchronous archive operation. Distinct worker threads
 * have independent contexts. Tracked allocation bytes exclude libc bookkeeping and libarchive
 * allocations outside the generated 7zip translation unit.
 */
class SevenZipBudget {
public:
  SevenZipBudget(std::size_t memoryLimit, std::uint64_t workLimit, std::stop_token stop);
  ~SevenZipBudget();
  SevenZipBudget(const SevenZipBudget &) = delete;
  SevenZipBudget &operator=(const SevenZipBudget &) = delete;

  void check() const;
  bool work(std::uint64_t bytes, bool consume) noexcept;
  void *allocate(std::size_t bytes) noexcept;
  void *reallocate(void *memory, std::size_t bytes) noexcept;
  static void release(void *memory) noexcept;

private:
  std::size_t memoryLimit_{};
  std::size_t memory_{};
  std::uint64_t workLimit_{};
  std::uint64_t work_{};
  std::stop_token stop_;
  bool limited_{};
  bool cancelled_{};
  SevenZipBudget *previous_{};
};
} // namespace reader::formats
#endif
