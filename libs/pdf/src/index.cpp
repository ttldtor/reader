// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "syntax.hpp"

namespace reader_pdf::detail {
namespace {
std::size_t natural(const Value &value) {
  if (value.kind != Kind::NUMBER || value.number < 0 || value.number > 2147483647 ||
      value.number != std::floor(value.number)) {
    fail(ErrorCode::INVALID, "Invalid PDF object index");
  }
  return static_cast<std::size_t>(value.number);
}

std::size_t readField(std::span<const std::uint8_t> &input, std::size_t width, std::size_t defaultValue = 0) {
  if (!width)
    return defaultValue;
  if (width > sizeof(std::size_t) || width > input.size())
    fail(ErrorCode::INVALID, "Invalid PDF xref field");
  std::size_t value{};
  for (auto byte : input.first(width))
    value = value * 256 + byte;
  input = input.subspan(width);
  return value;
}

void unfilterRows(std::vector<std::uint8_t> &bytes, const Value &parameters, std::size_t columns) {
  if (parameters.kind != Kind::DICTIONARY)
    fail(ErrorCode::UNSUPPORTED, "Expected direct PDF xref DecodeParms");
  const auto &fields = parameters.dictionary;
  keys(fields, {"Predictor", "Columns", "Colors", "BitsPerComponent"});
  const auto parameter = [&](std::string_view key, std::size_t fallback) {
    const auto *v = optional(fields, key);
    return v ? natural(*v) : fallback;
  };
  const auto predictor = parameter("Predictor", 1);
  if (predictor == 1)
    return;
  if (predictor < 10 || predictor > 15 || parameter("Columns", 1) != columns || parameter("Colors", 1) != 1 ||
      parameter("BitsPerComponent", 8) != 8) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF xref predictor");
  }
  if (bytes.size() % (columns + 1))
    fail(ErrorCode::INVALID, "Incomplete PDF xref predictor row");
  std::size_t output{};
  for (std::size_t i = 0; i < bytes.size();) {
    const auto tag = bytes[i++];
    for (std::size_t x = 0; x < columns; ++x) {
      const int left = x ? bytes[output - 1] : 0;
      const int up = output >= columns ? bytes[output - columns] : 0;
      const int diagonal = x && output >= columns ? bytes[output - columns - 1] : 0;
      int delta{};
      switch (tag) {
      case 0:
        break;
      case 1:
        delta = left;
        break;
      case 2:
        delta = up;
        break;
      case 3:
        delta = (left + up) / 2;
        break;
      case 4: {
        const auto p = left + up - diagonal;
        const auto a = std::abs(p - left), b = std::abs(p - up), c = std::abs(p - diagonal);
        delta = a <= b && a <= c ? left : b <= c ? up : diagonal;
        break;
      }
      default:
        fail(ErrorCode::INVALID, "Unknown PDF xref predictor row");
      }
      bytes[output++] = static_cast<std::uint8_t>(bytes[i++] + delta);
    }
  }
  bytes.resize(output);
}
} // namespace

void readXref(const Resources &r, Object &object, std::size_t offset, std::map<std::size_t, Entry> &entries) {
  auto &fields = object.value.dictionary;
  keys(fields, {"Type", "Size", "Root", "Info", "ID", "W", "Index", "Filter", "Length", "DecodeParms", "Prev",
                "Encrypt", "Compress", "DocChecksum"});
  if (!object.stream || !named(required(fields, "Type"), "XRef"))
    fail(ErrorCode::INVALID, "Expected PDF xref stream");
  if (r.budget.limits.basicStructureOnly && (optional(fields, "Compress") || optional(fields, "DocChecksum"))) {
    fail(ErrorCode::UNSUPPORTED, "Xref metadata requires the extended PDF profile");
  }
  const auto count = positive(required(fields, "Size"));
  if (count > r.budget.limits.maxObjects)
    fail(ErrorCode::LIMIT, "PDF cross-reference limit exceeded");
  const auto &widths = required(fields, "W");
  if (widths.kind != Kind::ARRAY || widths.array.size() != 3)
    fail(ErrorCode::INVALID, "Invalid PDF xref widths");
  const auto a = natural(widths.array[0]), b = natural(widths.array[1]), c = natural(widths.array[2]);
  if (a > 8 || b > 8 || c > 8 || !b)
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF xref field widths");

  auto params = fields.extract("DecodeParms");
  auto bytes = r.read(object);
  if (!params.empty())
    unfilterRows(bytes, params.mapped(), a + b + c);
  std::span<const std::uint8_t> input(bytes);
  const auto range = [&](std::size_t first, std::size_t length) {
    if (first > count || length > count - first)
      fail(ErrorCode::INVALID, "Invalid PDF xref Index");
    for (std::size_t i = first; i < first + length; ++i) {
      r.budget.charge();
      const auto type = readField(input, a, 1);
      const auto field = readField(input, b);
      const auto generation = readField(input, c);
      if (type > 2)
        fail(ErrorCode::UNSUPPORTED, "Unknown PDF xref entry type");
      if ((type == 1 && (!field || field > offset)) || (type != 2 && generation > 65535) ||
          (type == 2 && (field == 0 || field >= count || generation >= count))) {
        fail(ErrorCode::INVALID, "Invalid PDF xref stream entry");
      }
      r.budget.allocate(sizeof(Entry) + 128);
      const Entry entry{field, type == 2 ? 0 : generation, type != 0, type == 2, generation};
      if (!entries.emplace(i, entry).second)
        fail(ErrorCode::INVALID, "Overlapping PDF xref indices");
    }
  };
  if (const auto *indices = optional(fields, "Index")) {
    if (indices->kind != Kind::ARRAY || indices->array.size() % 2)
      fail(ErrorCode::INVALID, "Invalid xref Index pairs");
    for (std::size_t i = 0; i < indices->array.size(); i += 2)
      range(natural(indices->array[i]), natural(indices->array[i + 1]));
  } else
    range(0, count);
  if (!input.empty())
    fail(ErrorCode::INVALID, "Unexpected trailing xref stream data");
}

PackedStream readPackedStream(const Resources &r, const Object &container) {
  if (!container.stream) {
    fail(ErrorCode::INVALID, "Missing PDF object stream");
  }

  const auto &fields = container.value.dictionary;
  keys(fields, {"Type", "N", "First", "Filter", "Length", "Extends"});
  if (!named(required(fields, "Type"), "ObjStm")) {
    fail(ErrorCode::INVALID, "Expected PDF object stream");
  }

  const auto count = positive(required(fields, "N"));
  const auto first = positive(required(fields, "First"));
  if (count > r.budget.limits.maxObjects) {
    fail(ErrorCode::LIMIT, "Too many packed PDF objects");
  }

  PackedStream stream;
  stream.bytes = r.read(container);
  if (first >= stream.bytes.size()) {
    fail(ErrorCode::INVALID, "Missing PDF object stream data");
  }

  const std::string_view data(reinterpret_cast<const char *>(stream.bytes.data()), stream.bytes.size());
  Lexer header(data.substr(0, first), r.budget);
  std::set<std::size_t> ids;
  r.budget.allocate(sizeof(std::pair<std::size_t, std::size_t>) * count);
  stream.index.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const auto number = header.integer();
    const auto start = header.integer();
    r.budget.allocate(128);
    if (!number || !ids.insert(number).second || start >= data.size() - first ||
        (i && first + start <= stream.index.back().second)) {
      fail(ErrorCode::INVALID, "Inconsistent PDF object stream directory");
    }
    stream.index.emplace_back(number, first + start);
  }

  header.skip();
  if (header.position != first) {
    fail(ErrorCode::INVALID, "Unexpected PDF object stream header");
  }

  return stream;
}

void unpackObjectStream(const Resources &r, std::size_t containerId, const std::map<std::size_t, Entry> &entries,
                        std::map<std::size_t, Object> &objects, const PackedStream &stream, std::size_t targetId) {
  const auto selected = entries.find(targetId);
  if (selected == entries.end() || !selected->second.active || !selected->second.packed ||
      selected->second.offset != containerId || selected->second.slot >= stream.index.size()) {
    fail(ErrorCode::INVALID, "Missing packed PDF object slot");
  }

  const auto slot = selected->second.slot;
  const auto [number, start] = stream.index[slot];
  if (number != targetId) {
    fail(ErrorCode::INVALID, "Inconsistent packed PDF object slot");
  }

  const auto end = slot + 1 < stream.index.size() ? stream.index[slot + 1].second : stream.bytes.size();
  const std::string_view data(reinterpret_cast<const char *>(stream.bytes.data()), stream.bytes.size());
  Lexer lexer(data.substr(start, end - start), r.budget);
  Object parsed;
  parsed.value = lexer.parse();
  lexer.skip();
  if (lexer.position != lexer.input.size()) {
    fail(ErrorCode::INVALID, "Trailing packed object data");
  }
  r.budget.allocate(sizeof(Object) + 128);
  if (!objects.emplace(number, std::move(parsed)).second) {
    fail(ErrorCode::INVALID, "Duplicate packed object");
  }
}

} // namespace reader_pdf::detail
