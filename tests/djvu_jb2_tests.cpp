// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
// Original protocol vectors. This isolated test substitutes arithmetic decisions, not JB2 records.
// Compile this file alone (without jb2.cpp or zp.cpp); the production decoder is included below.
#define ZpDecoder ScriptedJb2ZpDecoder
#include "../src/formats/djvu/jb2.cpp"
#undef ZpDecoder

#include <iostream>
#include <stdexcept>
#include <string>

namespace reader::djvu {
ScriptedJb2ZpDecoder::ScriptedJb2ZpDecoder(Bytes input, Context &context) : input_(input), context_(context) {
}

bool ScriptedJb2ZpDecoder::decodeBit(std::uint8_t &) {
  context_.step();

  if (position_ >= input_.size()) {
    invalid("Scripted JB2 decisions exhausted");
  }

  return input_[position_++] != 0;
}

std::size_t ScriptedJb2ZpDecoder::syntheticBytes() const noexcept {
  return 0;
}
} // namespace reader::djvu

namespace {
using namespace reader;
using namespace reader::djvu;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

// The number grammar chooses a sign, an expanding interval, then binary subdivision.
// Only decisions not implied by the caller's bounds are arithmetic-coded.
struct Script {
  std::vector<std::uint8_t> bits;

  void bit(bool value) {
    bits.push_back(static_cast<std::uint8_t>(value));
  }

  void number(std::int32_t value, std::int32_t low, std::int32_t high) {
    std::int64_t target = value;
    std::int64_t lo = low;
    std::int64_t hi = high;
    auto decision = [&](std::int64_t split) {
      const auto result = target >= split;

      if (lo < split && hi >= split) {
        bit(result);
      }

      return result;
    };

    if (!decision(0)) {
      target = -target - 1;

      const auto oldLow = lo;

      lo = -hi - 1;
      hi = -oldLow - 1;
    }

    std::int64_t boundary = 1;

    while (decision(boundary)) {
      boundary = boundary * 2 + 1;
    }

    std::int64_t interval = (boundary + 1) / 2;

    if (interval == 1) {
      return;
    }

    boundary -= interval / 2;

    while (interval > 1) {
      const auto upper = decision(boundary);

      interval /= 2;
      boundary += upper ? interval / 2 : -interval / 2;
    }
  }

  void record(std::int32_t type) {
    number(type, 0, 11);
  }

  void header(std::int32_t width, std::int32_t height, std::int32_t inherited = 0) {
    if (inherited) {
      record(9);
      number(inherited, 0, MAX_NUMBER);
    }

    record(0);
    number(width, 0, MAX_NUMBER);
    number(height, 0, MAX_NUMBER);
    bit(false);
  }

  void direct(std::int32_t width, std::int32_t height, std::initializer_list<bool> pixels) {
    number(width, 0, MAX_NUMBER);
    number(height, 0, MAX_NUMBER);

    for (const auto value : pixels) {
      bit(value);
    }
  }

  void reference(std::int32_t index, std::int32_t size) {
    number(index, 0, size - 1);
  }

  void refine(std::int32_t index, std::int32_t size, std::int32_t dw, std::int32_t dh,
              std::initializer_list<bool> pixels) {
    reference(index, size);
    number(dw, MIN_NUMBER, MAX_NUMBER);
    number(dh, MIN_NUMBER, MAX_NUMBER);

    for (const auto value : pixels) {
      bit(value);
    }
  }

  void coordinates(bool newLine, std::int32_t dx, std::int32_t dy) {
    bit(newLine);
    number(dx, MIN_NUMBER, MAX_NUMBER);
    number(dy, MIN_NUMBER, MAX_NUMBER);
  }
};

Context context() {
  return Context({}, 8 * 1024 * 1024, 1000000, 100000);
}

void checkNumbers() {
  for (const auto value : {-262143, -999, -2, -1, 0, 1, 2, 3, 99, 262142}) {
    Script script;

    script.number(value, MIN_NUMBER, MAX_NUMBER);

    auto ctx = context();
    ScriptedJb2ZpDecoder zp(script.bits, ctx);
    Numbers numbers(ctx);

    require(numbers.decode(zp, RECORD, MIN_NUMBER, MAX_NUMBER) == value, "signed number grammar");
  }
}

void checkImageRecords() {
  Script script;

  script.header(6, 5);
  script.record(1);
  script.direct(2, 2, {true, false, false, true});
  script.coordinates(true, 1, -2); // (0, 1)
  script.record(7);
  script.reference(0, 1);
  script.coordinates(false, 2, 0); // (3, 1)
  script.record(4);
  script.refine(0, 1, 0, 0, {true, true, true, true});
  script.coordinates(false, -1, 1); // (3, 2), overlaps the previous copy
  script.record(2);
  script.direct(1, 1, {true}); // dictionary-only: symbol 2
  script.record(5);
  script.refine(2, 3, 0, 0, {true}); // dictionary-only: symbol 3
  script.record(6);
  script.refine(3, 4, 0, 0, {true});
  script.coordinates(false, 1, 0); // (5, 1)
  script.record(3);
  script.direct(1, 1, {true});
  script.coordinates(false, -8, 0); // completely clipped on the left
  script.record(8);
  script.direct(1, 1, {true});
  script.number(6, 1, 6);
  script.number(1, 1, 5); // absolute (5, 0)
  script.record(10);
  script.number(2, 0, MAX_NUMBER);
  script.number('O', 0, 255);
  script.number('K', 0, 255);
  script.record(9);
  script.record(11);

  auto ctx = context();
  auto image = decodeJb2(script.bits, nullptr, ctx, true);

  require(image.width == 6 && image.height == 5 && image.blitCount == 6, "image dimensions/blit count");
  require(image.packedBitmap == Vector<std::uint8_t>({0, 0x18, 0x98, 0x4c, 0x04}, &ctx.memory),
          "top-down mask/all image records");
  require(image.blitIndex[2 * 6] == 0 && image.blitIndex[2 * 6 + 3] == 2 && image.blitIndex[3 * 6 + 4] == 1,
          "overlap keeps last foreground blit index");
  require(image.blitIndex[3 * 6 + 5] == 3 && image.blitIndex[4 * 6 + 5] == 5 && image.blitIndex[0] == -1,
          "foreground index and background");
}

void checkDictionaryOwnership() {
  Script script;

  script.header(0, 0);
  script.record(2);
  script.direct(3, 3, {false, false, false, false, true, false, false, false, false});
  script.record(5);
  script.refine(0, 1, 1, 0, {true, false});
  script.record(11);

  auto sourceContext = context();
  auto source = decodeJb2Dictionary(script.bits, nullptr, sourceContext);

  require(source.symbols.size() == 2 && source.symbols[0].width == 1 && source.symbols[0].height == 1,
          "dictionary crop/refinement");

  Script inherited;

  inherited.header(0, 0, 2);
  inherited.record(5);
  inherited.refine(1, 2, 0, 0, {true});
  inherited.record(11);

  auto destinationContext = context();
  auto destination = decodeJb2Dictionary(inherited.bits, &source, destinationContext);

  require(destination.symbols.size() == 3, "inherited dictionary references");
  require(destination.symbols[0].packedBitmap.data() != source.symbols[0].packedBitmap.data(),
          "inherited dictionary deep ownership");
  require(destination.symbols[0].packedBitmap.get_allocator().memory() == &destinationContext.memory,
          "inherited pixels use destination memory budget");

  source.symbols.clear();

  require(destination.symbols[0].packedBitmap[0] == 0x80, "source dictionary can be destroyed independently");
}

template <class Action> void expectError(Action action, ErrorCode code, const char *message) {
  try {
    action();
  } catch (const ReaderError &error) {
    require(error.code == code, message);

    return;
  }

  throw std::runtime_error(message);
}

void checkFailuresAndBudgets() {
  Script badStart;

  badStart.record(11);

  auto ctx = context();

  expectError(
    [&] {
      decodeJb2(badStart.bits, nullptr, ctx);
    },
    ErrorCode::INVALID_DOCUMENT, "invalid start rejected");
  require(ctx.memory.used() == 0, "failed decode releases numerical contexts");

  Script needsDictionary;

  needsDictionary.header(2, 2, 1);

  expectError(
    [&] {
      decodeJb2(needsDictionary.bits, nullptr, ctx);
    },
    ErrorCode::INVALID_DOCUMENT, "missing dictionary rejected");

  Script emptyReference;

  emptyReference.header(2, 2);
  emptyReference.record(7);

  expectError(
    [&] {
      decodeJb2(emptyReference.bits, nullptr, ctx);
    },
    ErrorCode::INVALID_DOCUMENT, "empty dictionary reference rejected");

  Script pageInDictionary;

  pageInDictionary.header(0, 0);
  pageInDictionary.record(7);

  expectError(
    [&] {
      decodeJb2Dictionary(pageInDictionary.bits, nullptr, ctx);
    },
    ErrorCode::INVALID_DOCUMENT, "page record in dictionary rejected");

  Script blank;

  blank.header(2, 2);
  blank.record(11);

  Context memoryLimited({}, 16, 1000, 1000);

  expectError(
    [&] {
      decodeJb2(blank.bits, nullptr, memoryLimited);
    },
    ErrorCode::LIMIT_EXCEEDED, "numeric arena uses memory limit");

  Context workLimited({}, 10000, 0, 1000);

  expectError(
    [&] {
      decodeJb2(blank.bits, nullptr, workLimited);
    },
    ErrorCode::LIMIT_EXCEEDED, "work limit");

  Context pixelsLimited({}, 10000, 10000, 3);

  expectError(
    [&] {
      decodeJb2(blank.bits, nullptr, pixelsLimited);
    },
    ErrorCode::LIMIT_EXCEEDED, "pixel limit");

  std::stop_source stop;

  stop.request_stop();

  Context cancelled(stop.get_token(), 10000, 10000, 1000);

  expectError(
    [&] {
      decodeJb2(blank.bits, nullptr, cancelled);
    },
    ErrorCode::IO_ERROR, "cancellation");
}
} // namespace

int main() {
  try {
    checkNumbers();
    checkImageRecords();
    checkDictionaryOwnership();
    checkFailuresAndBudgets();
    std::cout << "JB2 original scripted protocol vectors passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
