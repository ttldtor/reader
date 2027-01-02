// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "process_color.hpp"
#include "syntax.hpp"

namespace reader_pdf::detail {
namespace {
const Dictionary &functionDictionary(const Resources &r, const Value &value) {
  if (value.kind == Kind::REFERENCE) {
    try {
      return r.dictionary(value);
    } catch (const Error &error) {
      if (error.code() != ErrorCode::INVALID || std::string_view(error.what()) != "PDF stream used as a plain value") {
        throw;
      }
    }

    return r.stream(value).value.dictionary;
  }

  return r.dictionary(value);
}

double scalar(const Resources &r, const Value &value) {
  const auto &v = r.resolve(value);
  if (v.kind != Kind::NUMBER || !std::isfinite(v.number)) {
    fail(ErrorCode::INVALID, "Expected finite PDF scalar");
  }

  return v.number;
}

std::vector<double> numberArray(const Resources &r, const Value &value, std::size_t maximum = 64) {
  const auto &v = r.resolve(value);
  if (v.kind != Kind::ARRAY || v.array.size() > maximum) {
    fail(ErrorCode::INVALID, "Invalid PDF numeric array");
  }

  r.budget.allocate(v.array.size() * sizeof(double));
  std::vector<double> result;
  result.reserve(v.array.size());
  for (const auto &item : v.array) {
    result.push_back(scalar(r, item));
  }

  return result;
}

Color deviceColor(std::span<const double> v) {
  const auto channel = [](double x) {
    return static_cast<std::uint8_t>(std::lround(255 * std::clamp(x, 0.0, 1.0)));
  };
  if (v.size() == 4) {
    return processColor(v);
  }
  if (v.size() != 1 && v.size() != 3) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF process color component count");
  }

  return {channel(v[0]), channel(v.size() == 1 ? v[0] : v[1]), channel(v.size() == 1 ? v[0] : v[2])};
}

// Parsed function data owns its samples and calculator instructions. Evaluating
// a lookup table does not repeatedly tokenize resource dictionaries or streams.
struct FunctionProgram {
  unsigned type{}, components{1};
  std::array<double, 2> domain{0, 1};
  std::vector<double> range, from, to, bounds, encode, decode;
  std::vector<FunctionProgram> children;
  std::vector<std::uint8_t> samples;
  std::size_t sampleCount{};
  double exponent{1};

  struct Instruction {
    std::string op;
    double number{};
    bool literal{};
  };

  std::vector<Instruction> instructions;

  std::vector<double> evaluate(double input, Budget &budget) const {
    budget.charge();
    const auto t = std::clamp(input, domain[0], domain[1]);
    std::vector<double> result;
    budget.allocate(4 * sizeof(double));
    result.reserve(4);
    if (type == 2) {
      const auto weight = std::pow(t, exponent);
      for (unsigned i = 0; i < components; ++i) {
        result.push_back(from[i] + weight * (to[i] - from[i]));
      }
    } else if (type == 3) {
      const auto index = static_cast<std::size_t>(std::upper_bound(bounds.begin(), bounds.end(), t) - bounds.begin());
      const auto lo = index ? bounds[index - 1] : domain[0];
      const auto hi = index == bounds.size() ? domain[1] : bounds[index];
      result = children[index].evaluate(encode[index * 2] + (hi == lo ? 0 : (t - lo) / (hi - lo)) *
                                                              (encode[index * 2 + 1] - encode[index * 2]),
                                        budget);
    } else if (type == 0) {
      const auto pos = std::clamp(encode[0] + (t - domain[0]) / (domain[1] - domain[0]) * (encode[1] - encode[0]), 0.0,
                                  double(sampleCount - 1));
      const auto first = static_cast<std::size_t>(pos), last = std::min(first + 1, sampleCount - 1);
      for (unsigned i = 0; i < components; ++i) {
        const auto value =
          (samples[first * components + i] * (1 - (pos - first)) + samples[last * components + i] * (pos - first)) /
          255.0;
        result.push_back(decode[2 * i] + value * (decode[2 * i + 1] - decode[2 * i]));
      }
    } else {
      std::array<double, 64> stack{};
      std::size_t count{1};
      stack[0] = t;
      const auto pop = [&]() {
        if (!count) {
          fail(ErrorCode::INVALID, "PDF calculator stack underflow");
        }

        return stack[--count];
      };
      const auto push = [&](double value) {
        if (count == stack.size()) {
          fail(ErrorCode::LIMIT, "PDF calculator stack limit exceeded");
        }
        if (!std::isfinite(value)) {
          fail(ErrorCode::INVALID, "Nonfinite PDF calculator result");
        }
        stack[count++] = value;
      };
      for (const auto &step : instructions) {
        budget.charge();
        const auto &op = step.op;
        if (step.literal) {
          push(step.number);
        } else if (op == "cvr") {
          const auto x = pop();
          push(x);
        } else if (op == "dup") {
          const auto x = pop();
          push(x);
          push(x);
        } else if (op == "pop") {
          pop();
        } else if (op == "exch") {
          const auto b = pop(), a = pop();
          push(b);
          push(a);
        } else if (op == "index") {
          const auto n = pop();
          if (n < 0 || std::floor(n) != n || n >= count) {
            fail(ErrorCode::INVALID, "Invalid PDF calculator index");
          }
          push(stack[count - 1 - static_cast<std::size_t>(n)]);
        } else if (op == "roll") {
          const auto shift = pop(), n = pop();
          if (n < 0 || std::floor(n) != n || n > count || std::floor(shift) != shift || std::abs(shift) > 1000000) {
            fail(ErrorCode::INVALID, "Invalid PDF calculator roll");
          }
          const auto size = static_cast<std::size_t>(n);
          if (size) {
            auto start = stack.begin() + count - size, end = stack.begin() + count;
            auto offset = static_cast<long long>(shift) % static_cast<long long>(size);
            if (offset < 0) {
              offset += size;
            }
            std::rotate(start, end - offset, end);
          }
        } else {
          const auto b = pop(), a = pop();
          if (op == "add") {
            push(a + b);
          } else if (op == "sub") {
            push(a - b);
          } else if (op == "mul") {
            push(a * b);
          } else if (op == "div") {
            push(a / b);
          } else if (op == "min") {
            push(std::min(a, b));
          } else if (op == "max") {
            push(std::max(a, b));
          } else {
            fail(ErrorCode::UNSUPPORTED, "Unsupported PDF calculator operator");
          }
        }
      }
      if (count > 4) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF function output count");
      }
      result.assign(stack.begin(), stack.begin() + count);
    }
    if (result.size() != components) {
      fail(ErrorCode::INVALID, "Invalid PDF function output count");
    }
    for (unsigned i = 0; i < components; ++i) {
      if (!std::isfinite(result[i])) {
        fail(ErrorCode::INVALID, "Nonfinite PDF function output");
      }
      if (!range.empty()) {
        result[i] = std::clamp(result[i], range[i * 2], range[i * 2 + 1]);
      }
    }

    return result;
  }
};

unsigned boundedInteger(const Resources &r, const Value &value, unsigned maximum) {
  const auto n = scalar(r, value);
  if (n < 0 || std::floor(n) != n || n > maximum) {
    fail(ErrorCode::INVALID, "Invalid bounded PDF integer");
  }

  return static_cast<unsigned>(n);
}

FunctionProgram compileFunction(const Resources &r, const Value &reference, std::size_t depth = 0) {
  if (depth >= r.budget.limits.maxDepth) {
    fail(ErrorCode::LIMIT, "PDF function recursion limit exceeded");
  }
  r.budget.charge();
  const auto &dict = functionDictionary(r, reference);
  FunctionProgram result;
  result.type = boundedInteger(r, required(dict, "FunctionType"), 4);
  auto domain = numberArray(r, required(dict, "Domain"), 2);
  if (domain.size() != 2 || domain[0] >= domain[1]) {
    fail(ErrorCode::INVALID, "Invalid PDF function domain");
  }
  std::copy(domain.begin(), domain.end(), result.domain.begin());
  if (const auto *range = optional(dict, "Range")) {
    result.range = numberArray(r, *range, 8);
    if (result.range.empty() || result.range.size() % 2) {
      fail(ErrorCode::INVALID, "Invalid PDF function output range");
    }
    for (std::size_t i = 0; i < result.range.size(); i += 2) {
      if (result.range[i] > result.range[i + 1]) {
        fail(ErrorCode::INVALID, "Inverted PDF function range");
      }
    }
  }
  if (result.type == 2) {
    result.from = optional(dict, "C0") ? numberArray(r, *optional(dict, "C0"), 4) : std::vector<double>{0};
    result.to = optional(dict, "C1") ? numberArray(r, *optional(dict, "C1"), 4) : std::vector<double>{1};
    result.exponent = scalar(r, required(dict, "N"));
    if (result.from.empty() || result.from.size() != result.to.size() || result.exponent < 0) {
      fail(ErrorCode::INVALID, "Invalid PDF exponential function");
    }
    result.components = static_cast<unsigned>(result.from.size());
  } else if (result.type == 3) {
    const auto &parts = r.resolve(required(dict, "Functions"));
    result.bounds = numberArray(r, required(dict, "Bounds"), 256);
    result.encode = numberArray(r, required(dict, "Encode"), 514);
    if (parts.kind != Kind::ARRAY || parts.array.empty() || parts.array.size() != result.bounds.size() + 1 ||
        result.encode.size() != parts.array.size() * 2 || !std::is_sorted(result.bounds.begin(), result.bounds.end()) ||
        std::adjacent_find(result.bounds.begin(), result.bounds.end()) != result.bounds.end() ||
        (!result.bounds.empty() && (result.bounds.front() < domain[0] || result.bounds.back() > domain[1]))) {
      fail(ErrorCode::INVALID, "Invalid PDF stitching function");
    }
    r.budget.allocate(parts.array.size() * sizeof(FunctionProgram));
    result.children.reserve(parts.array.size());
    for (const auto &child : parts.array) {
      result.children.push_back(compileFunction(r, child, depth + 1));
    }
    result.components = result.children.front().components;
    for (const auto &child : result.children) {
      if (child.components != result.components) {
        fail(ErrorCode::INVALID, "Inconsistent PDF stitching output count");
      }
    }
  } else if (result.type == 0) {
    auto size = numberArray(r, required(dict, "Size"), 1);
    const auto bits = boundedInteger(r, required(dict, "BitsPerSample"), 32);
    if (size.size() != 1 || size[0] < 1 || size[0] > 65536 || std::floor(size[0]) != size[0] || bits != 8 ||
        result.range.empty()) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported sampled PDF function profile");
    }
    if (const auto *order = optional(dict, "Order"); order && scalar(r, *order) != 1) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF sample interpolation order");
    }
    result.sampleCount = static_cast<std::size_t>(size[0]);
    result.components = static_cast<unsigned>(result.range.size() / 2);
    result.samples = r.read(r.stream(reference));
    if (result.samples.size() != result.sampleCount * result.components) {
      fail(ErrorCode::INVALID, "Invalid PDF function sample count");
    }
    result.encode = optional(dict, "Encode") ? numberArray(r, *optional(dict, "Encode"), 2)
                                             : std::vector<double>{0, double(result.sampleCount - 1)};
    result.decode = optional(dict, "Decode") ? numberArray(r, *optional(dict, "Decode"), 8) : result.range;
    if (result.encode.size() != 2 || result.decode.size() != result.range.size()) {
      fail(ErrorCode::INVALID, "Invalid PDF sampled function mapping");
    }
  } else if (result.type == 4) {
    if (result.range.empty()) {
      fail(ErrorCode::INVALID, "Missing PDF calculator output range");
    }
    result.components = static_cast<unsigned>(result.range.size() / 2);
    const auto bytes = r.read(r.stream(reference));
    std::string_view program(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    Lexer lexer(program, r.budget);
    lexer.skip();
    if (lexer.position == program.size() || program[lexer.position++] != '{') {
      fail(ErrorCode::INVALID, "Missing PDF calculator procedure");
    }
    bool closed{};
    while (true) {
      lexer.skip();
      if (lexer.position >= program.size()) {
        break;
      }
      if (program[lexer.position] == '}') {
        ++lexer.position;
        closed = true;
        break;
      }
      FunctionProgram::Instruction step;
      const auto ch = program[lexer.position];
      if (std::string_view("0123456789.+-").find(ch) != std::string_view::npos) {
        const auto v = lexer.parse(0, false);
        if (v.kind != Kind::NUMBER) {
          fail(ErrorCode::INVALID, "Invalid PDF calculator number");
        }
        step.literal = true;
        step.number = v.number;
      } else {
        const auto op = lexer.word();
        if (op != "add" && op != "sub" && op != "mul" && op != "div" && op != "min" && op != "max" && op != "exch" &&
            op != "pop" && op != "dup" && op != "index" && op != "roll" && op != "cvr") {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF calculator operator");
        }
        step.op = op;
      }
      r.budget.allocate(2 * sizeof(FunctionProgram::Instruction) + step.op.size());
      result.instructions.push_back(std::move(step));
    }
    lexer.skip();
    if (!closed || lexer.position != program.size()) {
      fail(ErrorCode::INVALID, "Unbalanced PDF calculator function");
    }
  } else {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF function type");
  }
  if (!result.range.empty() && result.range.size() != result.components * 2) {
    fail(ErrorCode::INVALID, "Inconsistent PDF function output range");
  }

  return result;
}

// The fast DeviceN path is valid only for a projection onto CMYK.
// Prove that the supplied tint transform is that projection. An arbitrary
// tint transform can produce different colors even for standard ink names.
void checkProcessTint(const Resources &r, const Value &ref, std::span<const unsigned char> order) {
  const auto &stream = r.stream(ref);
  const auto &fields = stream.value.dictionary;
  const auto type = boundedInteger(r, required(fields, "FunctionType"), 4);
  const auto unit = [&](std::string_view key, std::size_t count) {
    const auto values = numberArray(r, required(fields, key), 8);
    if (values.size() != count * 2) {
      return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (values[2 * i] != 0 || values[2 * i + 1] != 1) {
        return false;
      }
    }
    return true;
  };
  if (!unit("Domain", order.size()) || !unit("Range", 4)) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF process tint ranges");
  }
  const auto bytes = r.read(stream);
  if (type == 4) {
    // Accept only literal zero insertions and fixed rotations. The stack
    // contains symbolic one-based output channels, zero for an absent ink.
    std::array<unsigned char, 4> channels{};
    std::copy(order.begin(), order.end(), channels.begin());
    Lexer lexer({reinterpret_cast<const char *>(bytes.data()), bytes.size()}, r.budget);
    lexer.skip();
    if (lexer.position == bytes.size() || bytes[lexer.position++] != '{') {
      fail(ErrorCode::INVALID, "Invalid process tint procedure");
    }
    for (std::size_t n = order.size(); n < channels.size(); ++n) {
      if (!lexer.take("0")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported process tint operation");
      }
      const auto count = lexer.integer();
      if (!count || count > n + 1 || !lexer.take("1") || !lexer.take("roll")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported process tint rotation");
      }
      std::rotate(channels.begin() + n + 1 - count, channels.begin() + n, channels.begin() + n + 1);
    }
    if (!lexer.take("}")) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported process tint expression");
    }
    lexer.skip();
    if (lexer.position != bytes.size()) {
      fail(ErrorCode::INVALID, "Trailing process tint instructions");
    }
    for (std::size_t c = 0; c < channels.size(); ++c) {
      if (channels[c] && channels[c] != c + 1) {
        fail(ErrorCode::UNSUPPORTED, "Process tint reorders ink channels");
      }
    }
    return;
  }
  if (type != 0 || scalar(r, required(fields, "BitsPerSample")) != 8 || optional(fields, "Encode") ||
      optional(fields, "Decode") || optional(fields, "Order")) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported process tint function");
  }
  const auto size = numberArray(r, required(fields, "Size"), 4);
  if (size.size() != order.size()) {
    fail(ErrorCode::INVALID, "Inconsistent process tint dimensions");
  }
  std::size_t total = 4;
  for (auto dimension : size) {
    if (dimension < 2 || dimension > 65536 || std::floor(dimension) != dimension ||
        total > bytes.size() / static_cast<std::size_t>(dimension)) {
      fail(ErrorCode::INVALID, "Invalid process tint grid");
    }
    total *= static_cast<std::size_t>(dimension);
  }
  if (total != bytes.size()) {
    fail(ErrorCode::INVALID, "Unexpected process tint sample count");
  }
  for (std::size_t i = 0; i < total; i += 4) {
    r.budget.charge(4);
    std::array<double, 4> expected{};
    auto index = i / 4;
    for (std::size_t axis = 0; axis < size.size(); ++axis) {
      const auto samples = static_cast<std::size_t>(size[axis]);
      expected[order[axis] - 1] = 255.0 * (index % samples) / (samples - 1);
      index /= samples;
    }
    for (std::size_t c = 0; c < 4; ++c) {
      if (std::abs(bytes[i + c] - expected[c]) > 1) {
        fail(ErrorCode::UNSUPPORTED, "Nonlinear process tint grid");
      }
    }
  }
}

struct ColorSpace {
  unsigned components{1};
  bool indexed{};
  std::shared_ptr<const std::vector<Color>> palette;
  InkOrder process{};
};

Color colorValue(const ColorSpace &space, std::span<const double> values) {
  if (values.size() != space.components) {
    fail(ErrorCode::INVALID, "Wrong PDF color component count");
  }
  if (space.process[0]) {
    return processChannels(space.process, values);
  }
  if (!space.palette) {
    return deviceColor(values);
  }
  const auto index = space.indexed ? std::clamp(std::round(values[0]), 0.0, double(space.palette->size() - 1))
                                   : std::clamp(values[0], 0.0, 1.0) * (space.palette->size() - 1);
  const auto from = static_cast<std::size_t>(index), to = std::min(from + 1, space.palette->size() - 1);
  Color result;
  for (unsigned i = 0; i < 3; ++i) {
    result[i] = static_cast<std::uint8_t>(std::lround(
      (*space.palette)[from][i] + (index - from) * (double((*space.palette)[to][i]) - (*space.palette)[from][i])));
  }

  return result;
}

ColorSpace colorSpace(const Resources &r, const Value &reference, std::size_t depth = 0) {
  if (depth >= r.budget.limits.maxDepth) {
    fail(ErrorCode::LIMIT, "PDF color space depth exceeded");
  }
  const auto &value = r.resolve(reference);
  if (value.kind == Kind::NAME) {
    if (value.text == "DeviceRGB") {
      return {3};
    }
    if (value.text == "DeviceGray") {
      return {1};
    }
    if (value.text == "DeviceCMYK") {
      return {4};
    }
    fail(ErrorCode::UNSUPPORTED, "Unsupported named PDF color space");
  }
  if (value.kind != Kind::ARRAY || value.array.empty()) {
    fail(ErrorCode::INVALID, "Invalid PDF color space");
  }
  const auto &a = value.array;
  const auto &kind = r.resolve(a.front());
  if (named(kind, "CalRGB") && a.size() == 2 && !r.budget.limits.basicStructureOnly) {
    // A common calibrated space approximates the sRGB primaries with
    // a simple gamma curve. Keep this approximation restricted to that space.
    const auto &fields = r.dictionary(a[1]);
    keys(fields, {"WhitePoint", "Matrix", "Gamma", "BlackPoint"});
    const auto matchesCalibration = [&](std::string_view key, std::initializer_list<double> expected) {
      const auto *v = optional(fields, key);
      if (!v) {
        return false;
      }
      const auto supplied = numberArray(r, *v, expected.size());

      return std::equal(supplied.begin(), supplied.end(), expected.begin(), expected.end(),
                        [](double x, double y) { return std::abs(x - y) <= 0.001; });
    };
    if (matchesCalibration("WhitePoint", {0.9505, 1, 1.089}) &&
        matchesCalibration("Matrix", {.4124, .2126, .0193, .3576, .7152, .1192, .1805, .0722, .9505}) &&
        (matchesCalibration("Gamma", {2.2222, 2.2222, 2.2222}) || matchesCalibration("Gamma", {2.2, 2.2, 2.2})) &&
        (!optional(fields, "BlackPoint") || matchesCalibration("BlackPoint", {0, 0, 0}))) {
      return {3};
    }
    fail(ErrorCode::UNSUPPORTED, "Unsupported calibrated PDF RGB primaries");
  }
  if (named(kind, "ICCBased")) {
    if (r.budget.limits.basicStructureOnly) {
      fail(ErrorCode::UNSUPPORTED, "ICCBased fallback requires the extended PDF color profile");
    }

    if (a.size() != 2) {
      fail(ErrorCode::INVALID, "Invalid ICCBased PDF color space");
    }

    const auto &profile = r.stream(a[1]).value.dictionary;
    keys(profile, {"N", "Alternate", "Range", "Metadata", "Length", "Filter", "DecodeParms"});
    const auto channels = positive(r.resolve(required(profile, "N")));
    if (channels != 1 && channels != 3 && channels != 4) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported ICCBased component count");
    }

    if (const auto *range = optional(profile, "Range")) {
      const auto values = numberArray(r, *range, 8);
      if (values.size() != channels * 2) {
        fail(ErrorCode::INVALID, "Invalid ICCBased component range");
      }

      for (std::size_t i = 0; i < values.size(); i += 2) {
        if (values[i] != 0 || values[i + 1] != 1) {
          fail(ErrorCode::UNSUPPORTED, "ICCBased fallback requires unit component ranges");
        }
      }
    }

    // The core has no ICC color-management implementation. Use the authored
    // alternate or default device space as an explicitly approximate profile.
    if (const auto *alternate = optional(profile, "Alternate")) {
      auto result = colorSpace(r, *alternate, depth + 1);
      if (result.components != channels || result.indexed) {
        fail(ErrorCode::INVALID, "ICCBased alternate has inconsistent components");
      }

      return result;
    }

    return {static_cast<unsigned>(channels)};
  }

  if (named(kind, "Separation") || named(kind, "DeviceN")) {
    if (a.size() < 4 || a.size() > 5) {
      fail(ErrorCode::INVALID, "Invalid PDF spot color space");
    }
    if (named(kind, "DeviceN")) {
      const auto &names = r.resolve(a[1]);
      if (names.kind != Kind::ARRAY || names.array.empty() || names.array.size() > 4) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF DeviceN colorants");
      }
      if (names.array.size() > 1) {
        if (r.budget.limits.basicStructureOnly || !named(r.resolve(a[2]), "DeviceCMYK")) {
          fail(ErrorCode::UNSUPPORTED, "Unsupported PDF DeviceN alternate");
        }
        // All colorants are already present in the process ink model.
        // No alternate tint program is evaluated in this case.
        constexpr std::array<std::string_view, 4> inks{"Cyan", "Magenta", "Yellow", "Black"};
        ColorSpace result{static_cast<unsigned>(names.array.size())};
        for (std::size_t i = 0; i < names.array.size(); ++i) {
          const auto &ink = r.resolve(names.array[i]);
          const auto it = std::find(inks.begin(), inks.end(), ink.text);
          if (ink.kind != Kind::NAME || it == inks.end()) {
            fail(ErrorCode::UNSUPPORTED, "Unknown PDF DeviceN process ink");
          }
          const auto channel = static_cast<unsigned char>(it - inks.begin() + 1);
          if (std::find(result.process.begin(), result.process.end(), channel) != result.process.end()) {
            fail(ErrorCode::INVALID, "Repeated PDF process colorant");
          }
          result.process[i] = channel;
        }
        checkProcessTint(r, a[3], std::span(result.process).first(names.array.size()));
        return result;
      }
    }
    const auto alternate = colorSpace(r, a[2], depth + 1);
    r.budget.allocate(256 * sizeof(Color) + sizeof(std::vector<Color>));
    auto palette = std::make_shared<std::vector<Color>>();
    palette->reserve(256);
    const auto function = compileFunction(r, a[3]);
    for (unsigned i = 0; i < 256; ++i) {
      palette->push_back(colorValue(alternate, function.evaluate(i / 255.0, r.budget)));
    }

    return {1, false, std::move(palette)};
  }
  if (named(kind, "Indexed")) {
    if (a.size() != 4) {
      fail(ErrorCode::INVALID, "Invalid indexed PDF color space");
    }
    const auto base = colorSpace(r, a[1], depth + 1);
    const std::size_t high = boundedInteger(r, a[2], 255);
    const auto entries = high + 1;
    if (base.indexed) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported indexed PDF color table");
    }
    std::vector<std::uint8_t> bytes;
    if (a[3].kind == Kind::STRING) {
      r.budget.allocate(a[3].text.size());
      bytes.assign(a[3].text.begin(), a[3].text.end());
    } else {
      bytes = r.read(r.stream(a[3]));
    }
    if (bytes.size() < entries * base.components) {
      fail(ErrorCode::INVALID, "Short indexed PDF color table");
    }
    r.budget.allocate(entries * sizeof(Color));
    auto palette = std::make_shared<std::vector<Color>>();
    palette->reserve(entries);
    for (std::size_t i = 0; i < entries; ++i) {
      std::array<double, 4> components{};
      for (unsigned c = 0; c < base.components; ++c) {
        components[c] = bytes[i * base.components + c] / 255.0;
      }
      palette->push_back(colorValue(base, std::span(components).first(base.components)));
    }

    return {1, true, std::move(palette)};
  }
  fail(ErrorCode::UNSUPPORTED, "Unsupported PDF color space family");
}
} // namespace
} // namespace reader_pdf::detail
