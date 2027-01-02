// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "cff_names.hpp"
#include "mac_roman.hpp"
#include "type1.hpp"
#include "syntax.hpp"
#include "win_ansi.hpp"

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
  if (v.kind != Kind::STRING || v.text.empty() || v.text.size() > 2 || (identity && v.text.size() != 2)) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported ToUnicode source code width");
  }

  return v.text.size() == 2 ? (static_cast<unsigned char>(v.text[0]) << 8) | static_cast<unsigned char>(v.text[1])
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

struct Encoding {
  bool builtin{true};
  bool winAnsi{};
  bool macRoman{};
  std::map<unsigned, std::string> names;
};

Encoding readEncoding(const Resources &r, const Value *value) {
  Encoding result;
  if (!value) {
    return result;
  }

  result.builtin = false;
  const auto &v = r.resolve(*value);
  std::string base = "StandardEncoding";
  const Value *differences{};
  if (v.kind == Kind::NAME) {
    base = v.text;
  } else if (v.kind == Kind::DICTIONARY) {
    if (const auto *b = optional(v.dictionary, "BaseEncoding")) {
      base = name(r, *b);
    } else {
      result.builtin = true;
    }

    differences = optional(v.dictionary, "Differences");
  } else {
    fail(ErrorCode::INVALID, "Invalid PDF font encoding");
  }

  result.winAnsi = base == "WinAnsiEncoding";
  result.macRoman = base == "MacRomanEncoding";
  if (base != "StandardEncoding" && !result.winAnsi && !result.macRoman) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF font encoding");
  }

  if (result.macRoman) {
    if (r.budget.limits.basicStructureOnly) {
      fail(ErrorCode::UNSUPPORTED, "MacRoman requires the extended native font profile");
    }

    for (unsigned c = 32; c < 256; ++c) {
      const auto scalar = c < 128 ? c : MAC_ROMAN[c - 128];
      const auto glyph = unicodeGlyphName(scalar);
      if (!glyph.empty() && glyph != ".notdef") {
        r.budget.charge();
        r.budget.allocate(96 + glyph.size());
        result.names.emplace(c, glyph);
      }
    }
  }

  if (differences) {
    unsigned code = 256;
    for (const auto &entry : array(r, *differences)) {
      const auto &item = r.resolve(entry);
      if (item.kind == Kind::NUMBER) {
        code = integer(r, item, 255);
      } else {
        if (item.kind != Kind::NAME || code > 255) {
          fail(ErrorCode::INVALID, "Invalid PDF encoding difference");
        }

        r.budget.charge(1);
        r.budget.allocate(96 + item.text.size());
        result.names[code++] = item.text;
      }
    }
  }

  return result;
}

std::uint32_t glyphScalar(std::string_view glyph) {
  const auto dot = glyph.find('.');
  glyph = glyph.substr(0, dot);
  if (glyph.size() == 1) {
    return static_cast<unsigned char>(glyph.front());
  }

  if (glyph == "fi" || glyph == "f_i")
    return 0xfb01;
  if (glyph == "fl" || glyph == "f_l")
    return 0xfb02;
  if (glyph == "ff")
    return 0xfb00;
  if (glyph == "ffi")
    return 0xfb03;
  if (glyph == "ffl")
    return 0xfb04;
  if (glyph == "Ifraktur")
    return 0x2111;
  if (glyph == "figuredash")
    return 0x2012;
  if (glyph == "minute")
    return 0x2032;
  if (glyph == "H11006")
    return 0x25cf;
  if (glyph == "a73" || glyph == "H11022")
    return 0x25a0;
  if (glyph == "visiblespace")
    return 0x2423;

  if ((glyph.starts_with("uni") && glyph.size() == 7) ||
      (glyph.starts_with('u') && glyph.size() >= 5 && glyph.size() <= 7)) {
    const auto digits = glyph.substr(glyph.starts_with("uni") ? 3 : 1);
    std::uint32_t scalar{};
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), scalar, 16);
    if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size() && scalar <= 0x10ffff &&
        !(scalar >= 0xd800 && scalar <= 0xdfff)) {
      return scalar;
    }
  }

  for (std::uint32_t code = 32; code <= 255; ++code) {
    if (unicodeGlyphName(code) == glyph) {
      return code;
    }
  }

  constexpr std::uint32_t EXTRA[] = {
    0x131,  0x141,  0x142,  0x152,  0x153,  0x160,  0x161,  0x178,  0x17d,  0x17e,  0x3a9,  0x2202, 0x2206,
    0x220f, 0x2211, 0x221a, 0x221e, 0x222b, 0x2248, 0x2260, 0x2264, 0x2265, 0x25ca, 0xf8ff, 0x192,  0x2c6,
    0x2c7,  0x2d8,  0x2d9,  0x2da,  0x2db,  0x2dc,  0x2dd,  0x2013, 0x2014, 0x2018, 0x2019, 0x201a, 0x201c,
    0x201d, 0x201e, 0x2020, 0x2021, 0x2022, 0x2026, 0x2030, 0x2039, 0x203a, 0x2044, 0x20ac, 0x2122, 0x2212};
  for (auto code : EXTRA) {
    if (unicodeGlyphName(code) == glyph) {
      return code;
    }
  }

  return 0;
}

Glyph symbolGlyph(std::uint32_t scalar, const Charge &charge) {
  FontSpec spec;
  spec.base = "Times-Roman";
  spec.italic = scalar == 0x2111;
  const auto font = makeFont(std::move(spec), charge);
  if (scalar == 0xb0) {
    return font(0xb0, charge);
  }
  if (scalar == 0xa9) {
    auto outer = font('O', charge);
    auto inner = font('C', charge);
    for (auto &contour : inner.contours) {
      charge(contour.size(), 0);
      for (auto &point : contour) {
        point.x = point.x * .58 + .14;
        point.y = point.y * .58 + .13;
      }
    }
    charge(1, inner.contours.size() * sizeof(Contour));
    outer.contours.insert(outer.contours.end(), std::make_move_iterator(inner.contours.begin()),
                          std::make_move_iterator(inner.contours.end()));
    return outer;
  }

  if (scalar == 0x2111) {
    // Use the same original serif outline as the fallback face for this
    // mathematical letter. Its Unicode identity is retained separately.
    return font('I', charge);
  }

  auto upper = font('~', charge);
  auto lower = font('~', charge);
  for (auto *part : {&upper, &lower}) {
    for (auto &contour : part->contours) {
      charge(contour.size(), 0);
      for (auto &point : contour) {
        point.y += part == &upper ? .13 : -.13;
      }
    }
  }

  charge(1, lower.contours.size() * sizeof(Contour));
  upper.contours.insert(upper.contours.end(), std::make_move_iterator(lower.contours.begin()),
                        std::make_move_iterator(lower.contours.end()));
  return upper;
}

Glyph substituteGlyph(const Font &font, std::uint32_t scalar, const Charge &charge) {
  if (scalar == 0xfffd) {
    // An undefined WinAnsi slot has no recoverable character identity.
    // Keep an explicit .notdef outline and let PDF Widths set its advance.
    charge(1, sizeof(Glyph) + 2 * sizeof(Contour) + 10 * sizeof(Point));
    Glyph result;
    result.advance = .6;
    result.contours = {{{.05, 0}, {.55, 0}, {.55, .7}, {.05, .7}, {.05, 0}},
                       {{.1, .05}, {.1, .65}, {.5, .65}, {.5, .05}, {.1, .05}}};
    return result;
  }

  if (scalar == 0xa7) {
    // Original section sign assembled from the built-in curved S outline.
    // The two parts share the same stroke width and slant as the substitute.
    auto upper = font('S', charge);
    auto lower = font('S', charge);
    for (auto *part : {&upper, &lower}) {
      for (auto &contour : part->contours) {
        charge(contour.size(), 0);
        for (auto &point : contour) {
          point.x *= .75;
          point.y = point.y * .7 + (part == &upper ? .28 : -.08);
        }
      }
    }

    charge(1, lower.contours.size() * sizeof(Contour));
    upper.contours.insert(upper.contours.end(), std::make_move_iterator(lower.contours.begin()),
                          std::make_move_iterator(lower.contours.end()));
    upper.advance *= .75;
    return upper;
  }

  auto glyph = font(scalar, charge);
  if (scalar == 32) {
    // Preserve the established spacing-only fallback when Widths is absent.
    glyph.advance = .25;
  }

  return glyph;
}

std::string_view substituteFamily(std::string_view base) {
  const auto original = base;
  if (base.size() > 7 && base[6] == '+' && std::all_of(base.begin(), base.begin() + 6, [](char c) {
        return c >= 'A' && c <= 'Z';
      })) {
    base.remove_prefix(7);
  }

  const auto tag = base.find('+');
  if (tag != base.npos && tag >= 5 && tag <= 6 && std::all_of(base.begin(), base.begin() + tag, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
      })) {
    base.remove_prefix(tag + 1);
  }

  if (base == "Symbol" || base == "ZapfDingbats") {
    return base != original ? base : std::string_view{};
  }

  const auto family = base.substr(0, base.find_first_of(",-"));
  if (family == "Century" || family == "NewCenturySchlbk" || family == "Times New Roman") {
    return "Times-Roman";
  }
  if (family == "FranklinGothic" || family == "Calibri" || family == "Optima") {
    return "Helvetica";
  }

  if (base == "Arial" || base == "ArialMT" || base == "Arial,Bold" || base == "Arial,Italic" ||
      base == "Arial,BoldItalic" || base == "Arial-BoldMT" || base == "Arial-ItalicMT" ||
      base == "Arial-BoldItalicMT") {
    return "Helvetica";
  }

  if (base == "TimesNewRoman" || base == "TimesNewRomanPSMT" || base == "TimesNewRoman,Bold" ||
      base == "TimesNewRoman,Italic" || base == "TimesNewRoman,BoldItalic" || base == "TimesNewRomanPS-BoldMT" ||
      base == "TimesNewRomanPS-ItalicMT" || base == "TimesNewRomanPS-BoldItalicMT") {
    return "Times-Roman";
  }

  if (base == "CourierNew" || base == "CourierNewPSMT" || base == "CourierNew,Bold" || base == "CourierNew,Italic" ||
      base == "CourierNew,BoldItalic" || base == "CourierNewPS-BoldMT" || base == "CourierNewPS-ItalicMT" ||
      base == "CourierNewPS-BoldItalicMT") {
    return "Courier";
  }

  return {};
}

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
    const auto cidType = name(resources, required(*metrics, "Subtype"));
    if ((cidType != "CIDFontType2" && cidType != "CIDFontType0") || (gidMap && name(resources, *gidMap) != "Identity"))
      fail(ErrorCode::UNSUPPORTED, "Unsupported CID font mapping");
  }
  std::vector<std::uint8_t> type1;
  std::size_t clearLength{}, encryptedLength{};
  FontSpec spec;
  spec.base = name(resources, required(font, "BaseFont"));
  spec.identity = identity;
  spec.basicProfile = budget.limits.basicStructureOnly;
  spec.bold = spec.base.find("Bold") != std::string::npos || spec.base.find("Demi") != std::string::npos;
  spec.italic = spec.base.find("Ital") != std::string::npos || spec.base.find("Oblique") != std::string::npos;
  auto encoding = identity ? Encoding{} : readEncoding(resources, optional(font, "Encoding"));
  spec.winAnsi = encoding.winAnsi;
  spec.pdfEncoding = !encoding.builtin;
  if (const auto *descriptor = optional(*metrics, "FontDescriptor")) {
    const auto &dict = resources.dictionary(*descriptor);
    if (const auto *file = optional(dict, "FontFile2"))
      spec.truetype = resources.read(resources.stream(*file));
    else if (const auto *cffFile = optional(dict, "FontFile3")) {
      const auto &program = resources.stream(*cffFile);
      const auto &format = required(program.value.dictionary, "Subtype");
      if (!named(format, identity ? "CIDFontType0C" : "Type1C")) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported embedded FontFile3 format");
      }
      spec.cff = resources.read(program);
    } else if (const auto *file = optional(dict, "FontFile")) {
      if (resources.budget.limits.basicStructureOnly) {
        fail(ErrorCode::UNSUPPORTED, "Type 1 outlines require the extended PDF profile");
      }

      const auto &program = resources.stream(*file);
      const auto &fields = program.value.dictionary;
      clearLength = positive(resolved(resources, required(fields, "Length1")));
      encryptedLength = positive(resolved(resources, required(fields, "Length2")));
      type1 = resources.read(program);
    }
  }
  if (identity && spec.truetype.empty() && spec.cff.empty())
    fail(ErrorCode::UNSUPPORTED, "CIDFont requires embedded outlines");
  const bool missingTrueType = subtype == "TrueType" && spec.truetype.empty() && spec.cff.empty() && type1.empty();
  const auto substitute = spec.truetype.empty() && spec.cff.empty() && type1.empty() ? substituteFamily(spec.base) : std::string_view{};
  if (!substitute.empty()) {
    if (budget.limits.basicStructureOnly) {
      fail(ErrorCode::UNSUPPORTED, "Font substitution requires the extended native profile");
    }

    spec.base = substitute;
  }
  const bool symbol = spec.base == "Symbol";
  const bool dingbats = spec.base == "ZapfDingbats";
  if (spec.truetype.empty() && spec.cff.empty() && type1.empty() && !missingTrueType && !symbol && !dingbats) {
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
  if (identity && !optional(font, "ToUnicode") && budget.limits.basicStructureOnly)
    fail(ErrorCode::UNSUPPORTED, "Identity-H requires ToUnicode");
  const auto *toUnicode = optional(font, "ToUnicode");
  auto mapping = toUnicode ? cmap(resources, *toUnicode, identity) : std::map<unsigned, std::string>{};
  const bool encoded = !spec.cff.empty() || !type1.empty();
  const bool builtinTrueType = !spec.truetype.empty() && encoding.builtin && encoding.names.empty();
  if (!spec.truetype.empty() && !encoding.names.empty()) {
    spec.pdfEncoding = true;
  }
  const bool standard = !encoded && spec.truetype.empty();
  if (encoded) {
    for (const auto &[code, glyphName] : encoding.names) {
      (void)code;
      charge(1, sizeof(std::pair<const unsigned, std::string>) + 64 + glyphName.size());
    }

    spec.glyphNames = encoding.names;
  }
  Font engine;
  if ((missingTrueType && substitute.empty()) || ((symbol || dingbats) && standard)) {
    // Whitespace has no outline. A PDF may select an unembedded font solely
    // to insert a measured space between two embedded font runs.
    engine = [symbol, dingbats, extended = !budget.limits.basicStructureOnly](std::uint32_t scalar,
                                                                              const Charge &glyphCharge) {
      glyphCharge(1, sizeof(Glyph));
      Glyph glyph;
      if (scalar == 32) {
        glyph.advance = .25;
        return glyph;
      }

      if (symbol && extended && (scalar == 0x2111 || scalar == 0x2248 || scalar == 0xb0 || scalar == 0xa9)) {
        return symbolGlyph(scalar, glyphCharge);
      }

      if (dingbats && extended && scalar == 0x25a0) {
        glyphCharge(1, sizeof(Contour) + 5 * sizeof(Point));
        glyph.advance = .761;
        glyph.contours.push_back({{.06, 0}, {.70, 0}, {.70, .7}, {.06, .7}, {.06, 0}});
        return glyph;
      }

      if (symbol && scalar == 0x2212) {
        // Original geometric minus for the standard Symbol face. PDF Widths
        // still controls its advance when one is present.
        glyphCharge(1, 2 * sizeof(Contour) + 10 * sizeof(Point));
        glyph.advance = .549;
        glyph.contours.push_back({{.055, .25}, {.494, .25}, {.494, .30}, {.055, .30}, {.055, .25}});
        return glyph;
      }

      fail(ErrorCode::UNSUPPORTED, "Visible outline requires an embedded font program");
    };
  } else if (!type1.empty()) {
    engine = makeType1(std::move(type1), clearLength, encryptedLength, std::move(spec.glyphNames), spec.pdfEncoding,
                       spec.winAnsi, charge);
  } else {
    engine = makeFont(std::move(spec), charge);
    if (!substitute.empty()) {
      engine = [fallback = std::move(engine)](std::uint32_t scalar, const Charge &glyphCharge) {
        return substituteGlyph(fallback, scalar, glyphCharge);
      };
    }
  }
  return [substituted = !substitute.empty(), builtinTrueType, builtinSymbol = symbol && encoding.builtin,
          basicProfile = budget.limits.basicStructureOnly, identity, encoded, standard, encoding = std::move(encoding),
          widths = std::move(widths), defaultWidth, mapping = std::move(mapping), engine = std::move(engine), charge,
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
      if (found != mapping.end()) {
        charge(found->second.size(), found->second.size());
        text = found->second;
      }
    }
    if (!identity) {
      if (auto named = encoding.names.find(c); named != encoding.names.end()) {
        scalar = glyphScalar(named->second);
      } else if (builtinSymbol && c == 211 && !basicProfile) {
        scalar = 0xa9;
      } else if (encoding.macRoman && c >= 128) {
        scalar = MAC_ROMAN[c - 128];
      } else if (encoding.winAnsi) {
        if (basicProfile && (c == 127 || c == 129 || c == 141 || c == 143 || c == 144 || c == 157)) {
          fail(ErrorCode::UNSUPPORTED, "WinAnsi bullet aliases require the extended font profile");
        }

        scalar = winAnsiScalar(c);
      } else if (!encoding.builtin && !encoding.winAnsi) {
        scalar = standard && c >= 32 && c <= 126 ? c : glyphScalar(standardEncodingName(c));
      } else if (c < 32 || (!encoding.winAnsi && c > 126)) {
        scalar = 0;
      }
      if (substituted && encoding.winAnsi && !encoding.names.contains(c) && !winAnsiScalar(c)) {
        scalar = 0xfffd;
      }

      if (text.empty()) {
        charge(1, 4);
        utf8(text, scalar ? scalar : 0xfffd);
      }
      if (!encoded && !builtinTrueType && !scalar) {
        fail(ErrorCode::UNSUPPORTED, "Missing Unicode glyph mapping");
      }
    } else if (text.empty()) {
      charge(1, 3);
      utf8(text, 0xfffd);
    }
    auto entry = cache.find(c);
    if (entry == cache.end()) {
      charge(1, sizeof(Glyph) + 160);
      auto glyph = engine(identity || encoded || builtinTrueType ? c : scalar, charge);
      if (const auto found = widths.find(c); found != widths.end()) {
        if (substituted && glyph.advance > 0) {
          const auto scale = found->second / glyph.advance;
          for (auto &contour : glyph.contours) {
            charge(contour.size(), 0);
            for (auto &point : contour) {
              point.x *= scale;
              if (!std::isfinite(point.x)) {
                fail(ErrorCode::LIMIT, "Substitute glyph width is unrepresentable");
              }
            }
          }
        }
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
