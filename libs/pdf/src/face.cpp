// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "syntax.hpp"

namespace reader_pdf::detail {
namespace {
const Value &resolved(const Resources &r, const Value &v) {
  return r.resolve(v);
}

std::string name(const Resources &r, const Value &v) {
  const auto &value = resolved(r, v);
  if (value.kind != Kind::NAME)
    fail(ErrorCode::INVALID, "Expected PDF font name");
  r.budget.charge(value.text.size());
  r.budget.allocate(value.text.size());
  return value.text;
}

double number(const Resources &r, const Value &v) {
  const auto &value = resolved(r, v);
  if (value.kind != Kind::NUMBER || !std::isfinite(value.number))
    fail(ErrorCode::INVALID, "Expected PDF font number");
  return value.number;
}

unsigned integer(const Resources &r, const Value &v, unsigned maximum) {
  const double n = number(r, v);
  if (n < 0 || n > maximum || std::floor(n) != n)
    fail(ErrorCode::INVALID, "Invalid PDF font integer");
  return static_cast<unsigned>(n);
}

const std::vector<Value> &array(const Resources &r, const Value &v) {
  const auto &value = resolved(r, v);
  if (value.kind != Kind::ARRAY)
    fail(ErrorCode::INVALID, "Expected PDF font array");
  return value.array;
}

std::string unicode(std::string_view bytes, Budget &budget) {
  if (bytes.empty() || bytes.size() % 2)
    fail(ErrorCode::INVALID, "Invalid ToUnicode UTF-16BE");
  budget.charge(bytes.size());
  budget.allocate(bytes.size() * 2);
  std::string result;
  for (std::size_t i = 0; i < bytes.size(); i += 2) {
    auto u = (static_cast<unsigned char>(bytes[i]) << 8) | static_cast<unsigned char>(bytes[i + 1]);
    if (u >= 0xd800 && u <= 0xdbff) {
      if (i + 3 >= bytes.size())
        fail(ErrorCode::INVALID, "Invalid ToUnicode surrogate");
      const auto low = (static_cast<unsigned char>(bytes[i + 2]) << 8) | static_cast<unsigned char>(bytes[i + 3]);
      if (low < 0xdc00 || low > 0xdfff)
        fail(ErrorCode::INVALID, "Invalid ToUnicode surrogate");
      u = 0x10000 + ((u - 0xd800) << 10) + low - 0xdc00;
      i += 2;
    } else if (u >= 0xdc00 && u <= 0xdfff)
      fail(ErrorCode::INVALID, "Invalid ToUnicode surrogate");
    utf8(result, u);
  }
  return result;
}

unsigned code(const Value &v, bool identity) {
  if (v.kind != Kind::STRING || v.text.size() != (identity ? 2 : 1))
    fail(ErrorCode::UNSUPPORTED, "Identity-H requires two-byte CMap codes");
  return identity ? (static_cast<unsigned char>(v.text[0]) << 8) | static_cast<unsigned char>(v.text[1])
                  : static_cast<unsigned char>(v.text[0]);
}

std::map<unsigned, std::string> cmap(const Resources &r, const Value &value, bool identity) {
  auto bytes = r.read(r.stream(value));
  Lexer lexer(std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()), r.budget);
  std::map<unsigned, std::string> result;
  while (true) {
    lexer.skip();
    if (lexer.position == lexer.input.size())
      break;
    if (lexer.input[lexer.position] == '<' || lexer.input[lexer.position] == '[' ||
        lexer.input[lexer.position] == '(' || lexer.input[lexer.position] == '/') {
      lexer.parse(0, false);
      continue;
    }
    auto token = lexer.word();
    if (token == "usecmap" || token == "beginnotdefchar" || token == "beginnotdefrange")
      fail(ErrorCode::UNSUPPORTED, "Unsupported ToUnicode CMap feature");
    const bool chars = token == "beginbfchar", ranges = token == "beginbfrange";
    if (!chars && !ranges)
      continue;
    while (true) {
      lexer.skip();
      if (lexer.take(chars ? "endbfchar" : "endbfrange"))
        break;
      auto first = code(lexer.parse(0, false), identity);
      auto last = ranges ? code(lexer.parse(0, false), identity) : first;
      if (last < first)
        fail(ErrorCode::INVALID, "Invalid ToUnicode range");
      auto destination = lexer.parse(0, false);
      const auto count = static_cast<std::size_t>(last - first) + 1;
      r.budget.charge(count);
      if (count > r.budget.limits.maxObjects || result.size() > r.budget.limits.maxObjects - count)
        fail(ErrorCode::LIMIT, "ToUnicode mapping limit exceeded");
      if (destination.kind != Kind::STRING && destination.kind != Kind::ARRAY)
        fail(ErrorCode::INVALID, "Invalid ToUnicode destination");
      if (destination.kind == Kind::ARRAY && destination.array.size() != count)
        fail(ErrorCode::INVALID, "Invalid ToUnicode range array");
      for (std::size_t i = 0; i < count; ++i) {
        r.budget.allocate(destination.kind == Kind::ARRAY ? destination.array[i].text.size() : destination.text.size());
        std::string target;
        if (destination.kind == Kind::ARRAY) {
          if (destination.array[i].kind != Kind::STRING)
            fail(ErrorCode::INVALID, "Invalid ToUnicode destination");
          target = destination.array[i].text;
        } else {
          target = destination.text;
          auto carry = i;
          for (std::size_t j = target.size(); j > 0 && carry; --j) {
            carry += static_cast<unsigned char>(target[j - 1]);
            target[j - 1] = static_cast<char>(carry & 255);
            carry >>= 8;
          }
          if (carry)
            fail(ErrorCode::INVALID, "ToUnicode range overflow");
        }
        r.budget.allocate(sizeof(std::pair<const unsigned, std::string>) + 64);
        if (!result.emplace(first + static_cast<unsigned>(i), unicode(target, r.budget)).second)
          fail(ErrorCode::INVALID, "Duplicate ToUnicode mapping");
      }
    }
  }
  if (result.empty())
    fail(ErrorCode::UNSUPPORTED, "Empty ToUnicode CMap");
  return result;
}

constexpr std::array<std::uint16_t, 32> CP1252 = {0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
                                                  0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
                                                  0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                                  0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178};
} // namespace

Face loadFace(const Resources &resources, const Dictionary &font) {
  auto &budget = resources.budget;
  Charge charge = [budgetPtr = &budget](std::size_t work, std::size_t bytes) {
    budgetPtr->charge(work);
    budgetPtr->allocate(bytes);
  };
  const auto subtype = name(resources, required(font, "Subtype"));
  const bool identity = subtype == "Type0";
  if (!identity && subtype != "Type1" && subtype != "TrueType")
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF font subtype");
  const Dictionary *metrics = &font;
  if (identity) {
    if (name(resources, required(font, "Encoding")) != "Identity-H")
      fail(ErrorCode::UNSUPPORTED, "Unsupported composite font encoding");
    const auto &descendants = array(resources, required(font, "DescendantFonts"));
    if (descendants.size() != 1)
      fail(ErrorCode::UNSUPPORTED, "Unsupported descendant font count");
    metrics = &resources.dictionary(descendants.front());
    const auto *gidMap = optional(*metrics, "CIDToGIDMap");
    if (name(resources, required(*metrics, "Subtype")) != "CIDFontType2" ||
        (gidMap && name(resources, *gidMap) != "Identity"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported CID font mapping");
  }
  FontSpec spec;
  spec.base = name(resources, required(font, "BaseFont"));
  spec.identity = identity;
  spec.bold = spec.base.find("Bold") != std::string::npos;
  spec.italic = spec.base.find("Italic") != std::string::npos || spec.base.find("Oblique") != std::string::npos;
  if (const auto *encoding = optional(font, "Encoding")) {
    if (!identity) {
      auto enc = name(resources, *encoding);
      if (enc == "WinAnsiEncoding")
        spec.winAnsi = true;
      else if (enc != "StandardEncoding")
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF font encoding");
    }
  }
  if (const auto *descriptor = optional(*metrics, "FontDescriptor")) {
    const auto &dict = resources.dictionary(*descriptor);
    if (const auto *file = optional(dict, "FontFile2"))
      spec.truetype = resources.read(resources.stream(*file));
    else if (optional(dict, "FontFile") || optional(dict, "FontFile3"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported embedded font");
  }
  if (identity && spec.truetype.empty())
    fail(ErrorCode::UNSUPPORTED, "CIDFont requires embedded TrueType");
  if (subtype == "TrueType" && spec.truetype.empty())
    fail(ErrorCode::UNSUPPORTED, "TrueType font is not embedded");
  if (spec.truetype.empty()) {
    const auto base = spec.base;
    if (!(base == "Helvetica" || base == "Helvetica-Bold" || base == "Helvetica-Oblique" ||
          base == "Helvetica-BoldOblique" || base == "Courier" || base == "Courier-Bold" || base == "Courier-Oblique" ||
          base == "Courier-BoldOblique" || base == "Times-Roman" || base == "Times-Bold" || base == "Times-Italic" ||
          base == "Times-BoldItalic"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported standard font");
  }
  std::map<unsigned, double> widths;
  double defaultWidth = 1;
  if (identity) {
    if (const auto *dw = optional(*metrics, "DW"))
      defaultWidth = number(resources, *dw) / 1000;
    if (const auto *w = optional(*metrics, "W")) {
      const auto &entries = array(resources, *w);
      for (std::size_t i = 0; i < entries.size();) {
        auto first = integer(resources, entries[i++], 65535);
        if (i == entries.size())
          fail(ErrorCode::INVALID, "Invalid CID widths");
        const auto &next = resolved(resources, entries[i++]);
        if (next.kind == Kind::ARRAY) {
          if (next.array.size() > 65536 - first)
            fail(ErrorCode::INVALID, "Invalid CID widths");
          charge(next.array.size(), next.array.size() * 64);
          for (const auto &v : next.array)
            widths[first++] = number(resources, v) / 1000;
        } else {
          auto last = integer(resources, next, 65535);
          if (last < first || i == entries.size())
            fail(ErrorCode::INVALID, "Invalid CID width range");
          auto width = number(resources, entries[i++]) / 1000;
          charge(last - first + 1, (last - first + 1) * 64);
          for (auto j = first; j <= last; ++j)
            widths[j] = width;
        }
      }
    }
  } else if (const auto *w = optional(font, "Widths")) {
    auto first = integer(resources, required(font, "FirstChar"), 255);
    const auto &values = array(resources, *w);
    if (values.size() > 256 - first)
      fail(ErrorCode::INVALID, "Invalid font widths");
    charge(values.size(), values.size() * 64);
    for (const auto &v : values)
      widths[first++] = number(resources, v) / 1000;
  }
  if (identity && !optional(font, "ToUnicode"))
    fail(ErrorCode::UNSUPPORTED, "Identity-H requires ToUnicode");
  const auto *toUnicode = optional(font, "ToUnicode");
  auto mapping = toUnicode ? cmap(resources, *toUnicode, identity) : std::map<unsigned, std::string>{};
  auto engine = makeFont(std::move(spec), charge);
  const bool winAnsi =
    !identity && optional(font, "Encoding") && name(resources, *optional(font, "Encoding")) == "WinAnsiEncoding";
  return [identity, winAnsi, widths = std::move(widths), defaultWidth, mapping = std::move(mapping),
          engine = std::move(engine), charge,
          cache = std::map<unsigned, std::shared_ptr<const Glyph>>{}](std::string_view bytes) mutable -> Letter {
    if (bytes.empty() || (identity && bytes.size() < 2))
      fail(ErrorCode::INVALID, "Truncated PDF character code");
    unsigned c = static_cast<unsigned char>(bytes[0]);
    if (identity)
      c = (c << 8) | static_cast<unsigned char>(bytes[1]);
    std::string text;
    unsigned scalar = c;
    if (!mapping.empty()) {
      auto found = mapping.find(c);
      if (found == mapping.end())
        fail(ErrorCode::UNSUPPORTED, "Missing ToUnicode mapping");
      charge(found->second.size(), found->second.size());
      text = found->second;
    }
    if (!identity) {
      if (!winAnsi && (c < 32 || c > 126))
        fail(ErrorCode::UNSUPPORTED, "Unsupported StandardEncoding character");
      if (winAnsi && c >= 128 && c < 160)
        scalar = CP1252[c - 128];
      if (!scalar || (winAnsi && c < 32))
        fail(ErrorCode::UNSUPPORTED, "Undefined PDF character");
      if (mapping.empty()) {
        charge(1, 4);
        utf8(text, scalar);
      }
    }
    auto entry = cache.find(c);
    if (entry == cache.end()) {
      charge(1, sizeof(Glyph) + 160);
      auto glyph = engine(identity ? c : scalar, charge);
      if (const auto found = widths.find(c); found != widths.end()) {
        glyph.advance = found->second;
      } else if (identity) {
        glyph.advance = defaultWidth;
      }
      entry = cache.emplace(c, std::make_shared<const Glyph>(std::move(glyph))).first;
    }
    return {entry->second, std::move(text), identity ? 2u : 1u};
  };
}
} // namespace reader_pdf::detail
