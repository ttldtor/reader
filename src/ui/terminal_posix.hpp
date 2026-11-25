// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "reader/terminal.hpp"

namespace reader::detail {
// Open the POSIX transport after the exclusive, bounded geometry preflight.
std::unique_ptr<MixedTerminal> openPosixReaderTerminal(const ReaderTerminalOptions &options);
} // namespace reader::detail
