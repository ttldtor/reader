// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/formats/parse_budget.hpp"

#include <array>
#include <limits>
#include <stdexcept>

namespace {
using namespace reader;
using namespace reader::formats;

void check(bool value) {
  if (!value) {
    throw std::runtime_error("Parser budget contract failed");
  }
}

template <class Call> void rejects(ErrorCode expected, Call call) {
  try {
    call();
  } catch (const ReaderError &error) {
    check(error.code == expected);

    return;
  }

  throw std::runtime_error("Expected a bounded parser failure");
}
} // namespace

int main() {
  constexpr auto MAX = std::numeric_limits<std::size_t>::max();

  ParseBudget budget(MAX, "work");

  budget.chargeProduct(MAX, 0);
  budget.chargeProduct(0, MAX);
  check(budget.used() == 0);
  rejects(ErrorCode::LIMIT_EXCEEDED, [&] { budget.chargeProduct(MAX / 2 + 1, 2); });
  check(budget.remaining() == MAX);
  budget.chargeProduct(MAX / 2, 2);
  rejects(ErrorCode::LIMIT_EXCEEDED, [&] { budget.charge(2); });
  check(budget.remaining() == 1);
  budget.charge();
  budget.charge(0);
  rejects(ErrorCode::LIMIT_EXCEEDED, [&] { budget.charge(); });
  check(budget.used() == MAX);

  constexpr std::array<std::uint8_t, 3> BYTES{1, 2, 3};

  check(checkedSlice(BYTES, 1, 2, "input").data() == BYTES.data() + 1);
  check(checkedSlice(BYTES, 3, 0, "input").empty());
  check(checkedSlice({}, 0, 0, "input").empty());
  rejects(ErrorCode::INVALID_DOCUMENT, [&] { checkedSlice(BYTES, 3, 1, "input"); });
  rejects(ErrorCode::INVALID_DOCUMENT, [&] { checkedSlice(BYTES, MAX, 0, "input"); });
  rejects(ErrorCode::INVALID_DOCUMENT, [&] { checkedSlice(BYTES, 1, MAX, "input"); });
}
