// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <filesystem>
#include <string>

namespace reader::detail {
struct StateWriteMessages {
  const char *create;
  const char *allocate;
  const char *replace;
};

// Atomically replace one state file; throws ReaderError on I/O failure.
void atomicWrite(const std::filesystem::path &target, const std::string &data, StateWriteMessages messages);
} // namespace reader::detail
