// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "plain_text.hpp"
#include "rtf_hex.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

namespace reader::formats {
namespace {
// Keep recursive semantic frames within an ordinary Windows thread stack.
constexpr unsigned MAX_RTF_DEPTH = 64;
constexpr std::size_t MAX_CONTROL_WORD_BYTES = 32;
constexpr std::size_t MAX_STYLE_NAME_PROBE_BYTES = 128;

[[noreturn]] void invalidRtf(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

bool letter(unsigned char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool space(unsigned char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

int hexDigit(unsigned char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }

  if (ch >= 'a' && ch <= 'f') {
    return ch - 'a' + 10;
  }

  return ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

enum class Kind {
  END,
  OPEN,
  CLOSE,
  TEXT,
  BYTE,
  CONTROL,
  SYMBOL,
  BINARY
};

struct Token {
  Kind kind{Kind::END};
  std::size_t start{};
  std::string_view text;
  std::optional<std::int32_t> parameter;
  unsigned char symbol{};
};

struct Group {
  std::size_t start{};
  std::size_t body{};
  std::size_t close{};
  std::string_view destination;
  std::optional<std::int32_t> parameter;
  bool starred{};
};

constexpr std::int32_t DEFAULT_FONT_HALF_POINTS = 24;
constexpr std::int32_t DEFAULT_PAGE_TWIPS = 12240;
constexpr std::int32_t DEFAULT_MARGIN_TWIPS = 1800;
constexpr double TWIPS_PER_HALF_POINT = 10.0;
constexpr double MULTIPLE_LINE_UNITS = 240.0;

struct ParagraphMetrics {
  std::int32_t left{};
  std::int32_t right{};
  std::int32_t first{};
  std::int32_t before{};
  std::int32_t after{};
  std::int32_t line{};
  std::int32_t multiple{};
};

struct MetricOverrides {
  std::optional<std::int32_t> left;
  std::optional<std::int32_t> right;
  std::optional<std::int32_t> first;
  std::optional<std::int32_t> before;
  std::optional<std::int32_t> after;
  std::optional<std::int32_t> line;
  std::optional<std::int32_t> multiple;
};

struct MetricControl {
  std::string_view name;
  std::int32_t ParagraphMetrics::*value;
  std::optional<std::int32_t> MetricOverrides::*overrideValue;
};

constexpr std::array METRIC_CONTROLS{MetricControl{"li", &ParagraphMetrics::left, &MetricOverrides::left},
                                     MetricControl{"ri", &ParagraphMetrics::right, &MetricOverrides::right},
                                     MetricControl{"fi", &ParagraphMetrics::first, &MetricOverrides::first},
                                     MetricControl{"sb", &ParagraphMetrics::before, &MetricOverrides::before},
                                     MetricControl{"sa", &ParagraphMetrics::after, &MetricOverrides::after},
                                     MetricControl{"sl", &ParagraphMetrics::line, &MetricOverrides::line},
                                     MetricControl{"slmult", &ParagraphMetrics::multiple, &MetricOverrides::multiple}};

struct PageMetrics {
  std::int32_t width{DEFAULT_PAGE_TWIPS};
  std::int32_t left{DEFAULT_MARGIN_TWIPS};
  std::int32_t right{DEFAULT_MARGIN_TWIPS};
};

struct State {
  bool bold{};
  bool italic{};
  bool underline{};
  bool inlineCode{};
  bool hidden{};
  bool deleted{};
  std::int32_t font{};
  std::int32_t codepage{1252};
  std::size_t unicodeFallback{1};
  unsigned heading{};
  std::optional<Alignment> alignment;
  bool preformatted{};
  ParagraphMetrics metrics;
  std::array<bool, METRIC_CONTROLS.size()> directMetrics{};
  std::array<bool, METRIC_CONTROLS.size()> authoredMetrics{};
  bool directFontSize{};
  PageMetrics page;
  std::int32_t fontSize{DEFAULT_FONT_HALF_POINTS};
};

struct Properties {
  std::optional<bool> bold;
  std::optional<bool> italic;
  std::optional<bool> underline;
  std::optional<std::int32_t> font;
  std::optional<Alignment> alignment;
  std::optional<unsigned> heading;
  bool code{};
  MetricOverrides metrics;
  std::optional<std::int32_t> fontSize;
};

enum class Resolution {
  UNRESOLVED,
  RESOLVING,
  READY
};

struct Style {
  std::int32_t id{};
  bool character{};
  std::optional<std::int32_t> parent;
  Properties own;
  Properties effective;
  Resolution resolution{Resolution::UNRESOLVED};
};

struct Font {
  std::int32_t charset{};
  std::optional<std::int32_t> codepage;
};

struct UnicodeState {
  std::size_t skip{};
  std::optional<std::uint16_t> high;
  State state;
  std::string link;
};

struct Context {
  UnicodeState *unicode{};
  std::string *capture{};
  Style *style{};
  bool fontTable{};
  bool *markerFallback{};
  bool note{};
  std::string_view link;
};

struct ExportedLink {
  std::string base;
  std::string target;
  std::string marker;
  std::optional<std::size_t> sourceBlock;
  std::optional<std::size_t> targetBlock;
  std::size_t origin{};
};

struct Note {
  std::size_t group{};
  State state;
  std::size_t number{};
};

enum class PictureType {
  UNSUPPORTED,
  PNG,
  JPEG
};

struct Payload {
  std::string_view bytes;
  bool binary{};
};

struct Picture {
  PictureType type{PictureType::UNSUPPORTED};
  std::vector<Payload> payload;
  std::size_t size{};
  std::string key;
};

enum class Alternative {
  NONE,
  PRIMARY_UNSUPPORTED,
  PRIMARY_EMITTED
};

class Rtf {
public:
  Rtf(std::span<const std::uint8_t> bytes, const Limits &limits)
      : input(bytes.empty() ? "" : reinterpret_cast<const char *>(bytes.data()), bytes.size()), limits(limits),
        writer(document, limits, limits.maxTextParagraphBytes) {
  }

  Document load() {
    requireSize(input.size(), limits.maxFileBytes, "RTF file");
    requireSize(input.size(), limits.maxExpandedBytes, "RTF source");
    indexGroups();

    UnicodeState unicode;
    Context context{&unicode};
    State state;

    renderGroup(groups.at(0), state, context, 0, true);
    completeUnicode(unicode);
    flushParagraph();

    for (const auto &note : notes) {
      writer.anchor("reader:rtf:note:" + std::to_string(note.number));

      State noteState = note.state;
      UnicodeState noteUnicode;
      Context noteContext{&noteUnicode};

      noteState.heading = 0;
      noteState.preformatted = false;
      noteContext.note = true;
      emit("[" + std::to_string(note.number) + "] ", noteState, noteContext);
      renderRange(groups.at(note.group), noteState, noteContext, 0);
      completeUnicode(noteUnicode);
      flushParagraph();

      Span backlink;

      backlink.link = "reader:rtf:ref:" + std::to_string(note.number);
      backlink.underline = true;
      writer.text("[back]", backlink);
      writer.flush();
    }

    if (document.blocks.empty() || std::ranges::any_of(document.anchors, [&](const auto &entry) {
          return entry.second >= document.blocks.size();
        })) {
      count(document.blocks.size(), "Too many RTF blocks");
      document.blocks.emplace_back(Paragraph{});
    }

    resolveExportedLinks();

    // RTF bookmark strings are literal identities, not URI fragments.

    for (const auto &block : document.blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          if (!span.link.empty() && !document.anchors.contains(span.link)) {
            invalidRtf("RTF hyperlink names a missing internal bookmark");
          }
        }
      }
    }

    admitPictures();

    return std::move(document);
  }

private:
  std::string_view input;
  const Limits &limits;
  Document document;
  BlockWriter writer;
  std::unordered_map<std::size_t, Group> groups;
  std::unordered_map<std::int32_t, Font> fonts;
  std::unordered_map<std::int32_t, Style> paragraphStyles;
  std::unordered_map<std::int32_t, Style> characterStyles;
  std::unordered_set<std::string> bookmarks;
  std::vector<Note> notes;
  std::vector<ExportedLink> exportedLinks;
  std::unordered_map<std::string, std::size_t> exportedMarkers;
  std::vector<Picture> pictures;
  std::size_t work{};
  std::size_t auxiliaryBytes{};
  std::size_t payloadSlices{};
  std::int32_t defaultFont{};
  PageMetrics pageDefaults;
  bool paragraphActive{};
  State paragraphState;
  std::size_t codeGroup{};
  std::string headingTitle;
  std::string headingTarget;

  void count(std::size_t value, std::string_view message) const {
    if (value >= limits.maxBlocks) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(message));
    }
  }

  void event() {
    if (work >= limits.maxRtfWorkEvents) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF control/group work exceeds the configured limit");
    }

    ++work;
  }

  void chargeAuxiliary(std::size_t count) {
    if (count > limits.maxExpandedBytes - auxiliaryBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF auxiliary text exceeds the expanded-content limit");
    }

    auxiliaryBytes += count;
  }

  std::int32_t required(const Token &token) const {
    if (!token.parameter) {
      invalidRtf("RTF control requires an integer parameter");
    }

    return *token.parameter;
  }

  Token next(std::size_t &position, std::size_t end, bool account = true) {
    while (position < end && (input[position] == '\r' || input[position] == '\n')) {
      ++position;
    }

    Token token;

    token.start = position;

    if (position == end) {
      return token;
    }

    const auto ch = static_cast<unsigned char>(input[position++]);

    if (ch == '{' || ch == '}') {
      token.kind = ch == '{' ? Kind::OPEN : Kind::CLOSE;
    } else if (ch != '\\') {
      token.kind = Kind::TEXT;

      while (position < end && input[position] != '{' && input[position] != '}' && input[position] != '\\' &&
             input[position] != '\r' && input[position] != '\n') {
        ++position;
      }

      token.text = input.substr(token.start, position - token.start);

      return token;
    } else {
      if (position == end) {
        invalidRtf("Truncated RTF escape");
      }

      token.symbol = static_cast<unsigned char>(input[position++]);

      if (token.symbol == '\'') {
        token.kind = Kind::BYTE;
        token.text = input.substr(position, std::min<std::size_t>(2, end - position));
        token.symbol = decodeRtfHexByte(token.text);
        position += 2;
      } else if (!letter(token.symbol)) {
        token.kind = Kind::SYMBOL;
      } else {
        token.kind = Kind::CONTROL;

        const auto start = position - 1;

        while (position < end && letter(static_cast<unsigned char>(input[position]))) {
          if (position - start >= MAX_CONTROL_WORD_BYTES) {
            invalidRtf("RTF control word exceeds 32 letters");
          }

          ++position;
        }

        token.text = input.substr(start, position - start);

        const bool negative = position < end && input[position] == '-';

        if (negative) {
          ++position;
        }

        const auto digits = position;
        std::uint32_t value{};
        const auto maximum = negative ? std::uint32_t{2147483648u} : std::uint32_t{2147483647u};

        while (position < end && input[position] >= '0' && input[position] <= '9') {
          const auto digit = static_cast<unsigned>(input[position++] - '0');

          if (value > (maximum - digit) / 10) {
            invalidRtf("RTF integer parameter overflows signed 32 bits");
          }

          value = value * 10 + digit;
        }

        if (position != digits) {
          token.parameter =
            negative ? static_cast<std::int32_t>(-static_cast<std::int64_t>(value)) : static_cast<std::int32_t>(value);
        } else if (negative) {
          invalidRtf("RTF negative parameter has no digits");
        }

        if (position < end && input[position] == ' ') {
          ++position;
        }

        if (token.text == "bin") {
          const auto count = required(token);

          if (count < 0 || static_cast<std::size_t>(count) > end - position) {
            invalidRtf("Invalid or truncated RTF binary data");
          }

          token.kind = Kind::BINARY;
          token.text = input.substr(position, static_cast<std::size_t>(count));
          position += static_cast<std::size_t>(count);
        }
      }
    }

    if (account) {
      event();
    }

    return token;
  }

  void indexGroups() {
    if (input.empty() || input.front() != '{') {
      invalidRtf("RTF input must start with its root group");
    }

    std::vector<std::size_t> stack;
    std::size_t position{};
    bool closed{};

    while (position < input.size()) {
      const auto token = next(position, input.size());

      if (closed) {
        if (token.kind == Kind::END || (token.kind == Kind::TEXT && std::ranges::all_of(token.text, space))) {
          continue;
        }

        invalidRtf("Unexpected data after the RTF root group");
      }

      if (token.kind == Kind::OPEN) {
        requireSize(stack.size() + 1, MAX_RTF_DEPTH, "RTF nesting");
        count(groups.size(), "Too many RTF groups");

        Group group;
        std::size_t look = position;
        auto header = next(look, input.size(), false);

        group.start = token.start;
        group.body = position;

        if (header.kind == Kind::SYMBOL && header.symbol == '*') {
          group.starred = true;
          header = next(look, input.size(), false);
        }

        if (header.kind == Kind::CONTROL) {
          group.destination = header.text;
          group.parameter = header.parameter;
        }

        groups.emplace(group.start, group);
        stack.push_back(group.start);
      } else if (token.kind == Kind::CLOSE) {
        if (stack.empty()) {
          invalidRtf("Unmatched RTF closing brace");
        }

        groups.at(stack.back()).close = token.start;
        stack.pop_back();
        closed = stack.empty();
      }
    }

    if (!closed || !stack.empty()) {
      invalidRtf("Unterminated RTF group");
    }

    const auto &root = groups.at(0);

    if (root.starred || root.destination != "rtf" || root.parameter != 1) {
      invalidRtf("Only an RTF version 1 root document is supported");
    }
  }

  static void completeUnicode(const UnicodeState &unicode) {
    if (unicode.high) {
      invalidRtf("Unpaired RTF UTF-16 surrogate");
    }
  }

  void appendCapture(std::string &destination, std::string_view text) {
    if (text.size() > limits.maxTextParagraphBytes - destination.size()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF captured text exceeds the paragraph limit");
    }

    chargeAuxiliary(text.size());
    destination.append(text);
  }

  void flushParagraph() {
    if (!headingTarget.empty() && !headingTitle.empty()) {
      writer.contents(std::move(headingTitle), std::move(headingTarget), paragraphState.heading - 1);
    }

    writer.flush();
    paragraphActive = false;
    headingTitle.clear();
    headingTarget.clear();
  }

  static ParagraphGeometry geometry(const State &state) {
    const auto &page = state.page;
    const auto &metrics = state.metrics;
    const auto sourceWidth = static_cast<std::int64_t>(page.width) - page.left - page.right;
    const auto width =
      static_cast<double>(sourceWidth > 0 ? sourceWidth : DEFAULT_PAGE_TWIPS - 2 * DEFAULT_MARGIN_TWIPS);
    const auto fontHeight = state.fontSize * TWIPS_PER_HALF_POINT;
    const auto absoluteLine = metrics.line < 0 ? -static_cast<std::int64_t>(metrics.line) : metrics.line;
    const auto line = metrics.line == 0                      ? fontHeight
                      : metrics.multiple && metrics.line > 0 ? fontHeight * metrics.line / MULTIPLE_LINE_UNITS
                      : metrics.line > 0                     ? std::max(fontHeight, static_cast<double>(absoluteLine))
                                                             : static_cast<double>(absoluteLine);

    // Relative source geometry survives font/DPI differences without pretending
    // that a terminal cell is a physical paper measurement. Invalid page boxes
    // retain readable default proportions; layout clamps excessive metrics.
    return {static_cast<double>(metrics.left) / width, static_cast<double>(metrics.right) / width,
            static_cast<double>(metrics.first) / width, metrics.before / line, metrics.after / line};
  }

  void ensureParagraph(const State &state) {
    if (paragraphActive && (paragraphState.heading != state.heading || paragraphState.alignment != state.alignment ||
                            paragraphState.preformatted != state.preformatted)) {
      flushParagraph();
    }

    if (paragraphActive) {
      return;
    }

    paragraphActive = true;
    paragraphState = state;
    writer.paragraph(state.heading, state.alignment, state.preformatted, geometry(state));
    const auto &authored = state.authoredMetrics;
    writer.semantics(ParagraphRole::PROSE, {authored[0], authored[1], authored[2], authored[3], authored[4]});

    if (state.preformatted) {
      if (codeGroup == 0) {
        codeGroup = writer.nextCodeGroup();
      }

      writer.codeRegion(codeGroup, false, {});
    } else {
      codeGroup = 0;
    }

    if (state.heading != 0) {
      headingTarget = writer.generatedTarget();
      writer.anchor(headingTarget);
    }
  }

  void emit(std::string_view text, const State &state, Context &context, std::string_view link = {}) {
    if (text.empty() || context.fontTable || state.hidden || state.deleted) {
      return;
    }

    if (context.capture) {
      appendCapture(*context.capture, text);

      return;
    }

    // Match BlockWriter's discarded leading prose separators before capturing
    // paragraph metrics; header whitespace must not win over the body style.
    if (!paragraphActive && !state.preformatted && text.find_first_not_of(" \t\r\n\f") == std::string_view::npos) {
      return;
    }

    ensureParagraph(state);

    Span span;
    const auto target = link.empty() ? context.link : link;

    span.bold = state.bold;
    span.italic = state.italic;
    span.underline = state.underline || !target.empty();
    span.code = state.preformatted || state.inlineCode;
    chargeAuxiliary(target.size());
    span.link = target;
    writer.text(text, span);

    if (state.heading != 0) {
      appendCapture(headingTitle, text);
    }
  }

  void scalar(std::uint32_t value, const State &state, Context &context, std::string_view link = {}) {
    if (value == 0 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
      invalidRtf("Invalid RTF Unicode scalar");
    }

    char bytes[4];
    std::size_t size{};

    if (value < 0x80) {
      bytes[size++] = static_cast<char>(value);
    } else if (value < 0x800) {
      bytes[size++] = static_cast<char>(0xc0 | (value >> 6));
      bytes[size++] = static_cast<char>(0x80 | (value & 0x3f));
    } else if (value < 0x10000) {
      bytes[size++] = static_cast<char>(0xe0 | (value >> 12));
      bytes[size++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
      bytes[size++] = static_cast<char>(0x80 | (value & 0x3f));
    } else {
      bytes[size++] = static_cast<char>(0xf0 | (value >> 18));
      bytes[size++] = static_cast<char>(0x80 | ((value >> 12) & 0x3f));
      bytes[size++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
      bytes[size++] = static_cast<char>(0x80 | (value & 0x3f));
    }

    emit(std::string_view(bytes, size), state, context, link);
  }

  void unit(std::int32_t value, const State &state, Context &context) {
    if (value < -32768 || value > 32767) {
      invalidRtf("RTF Unicode unit must be a signed 16-bit value");
    }

    if (state.hidden || state.deleted || context.fontTable) {
      return;
    }

    auto &unicode = *context.unicode;
    const auto code = static_cast<std::uint16_t>(value);

    if (code >= 0xd800 && code <= 0xdbff) {
      completeUnicode(unicode);
      unicode.high = code;
      unicode.state = state;
      chargeAuxiliary(context.link.size());
      unicode.link = context.link;
    } else if (code >= 0xdc00 && code <= 0xdfff) {
      if (!unicode.high) {
        invalidRtf("RTF low surrogate has no high surrogate");
      }

      const auto combined = 0x10000u + (static_cast<std::uint32_t>(*unicode.high) - 0xd800u) * 0x400u + code - 0xdc00u;

      scalar(combined, unicode.state, context, unicode.link);
      unicode.high.reset();
      unicode.link.clear();
    } else {
      completeUnicode(unicode);
      scalar(code, state, context);
    }
  }

  std::int32_t fontCodepage(const State &state) const {
    const auto found = fonts.find(state.font);

    if (found == fonts.end()) {
      return state.codepage;
    }

    if (found->second.codepage) {
      return *found->second.codepage;
    }

    switch (found->second.charset) {
    case 0:
    case 1:
      return state.codepage;
    case 204:
      return 1251;
    case 128:
      return 932;
    case 129:
      return 949;
    case 134:
      return 936;
    case 136:
      return 950;
    case 161:
      return 1253;
    case 162:
      return 1254;
    case 163:
      return 1258;
    case 177:
      return 1255;
    case 178:
      return 1256;
    case 186:
      return 1257;
    case 222:
      return 874;
    case 238:
      return 1250;
    case 255:
      return 437;
    default:
      return -1;
    }
  }

  void legacy(std::string_view text, const State &state, Context &context) {
    if (context.fontTable || state.hidden || state.deleted) {
      return;
    }

    completeUnicode(*context.unicode);

    for (std::size_t position = 0; position < text.size();) {
      const auto start = position;

      while (position < text.size() && static_cast<unsigned char>(text[position]) < 128) {
        if (text[position] == 0) {
          invalidRtf("RTF text contains binary NUL");
        }

        ++position;
      }

      emit(text.substr(start, position - start), state, context);

      if (position == text.size()) {
        break;
      }

      const auto codepage = fontCodepage(state);
      const auto byte = static_cast<std::uint8_t>(text[position++]);

      if (codepage != 1251 && codepage != 1252) {
        if (context.style) {
          emit("?", state, context);

          continue;
        }

        if (context.markerFallback) {
          if (!*context.markerFallback) {
            scalar(0x2022, state, context);
            emit(" ", state, context);
            *context.markerFallback = true;
          }

          continue;
        }

        throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT,
                          "Active non-ASCII RTF font codepage is unsupported: " + std::to_string(codepage));
      }

      // Decode one legacy byte only: BOM sniffing across adjacent RTF bytes
      // would silently discard legitimate EF BB BF or reject FF FE sequences.
      const auto decoded = decodeText(
        std::span(&byte, 1), codepage == 1251 ? TextEncoding::WINDOWS_1251 : TextEncoding::WINDOWS_1252, limits);

      emit(decoded, state, context);
    }
  }

  static void overlay(Properties &destination, const Properties &source) {
    if (source.bold) {
      destination.bold = source.bold;
    }

    if (source.italic) {
      destination.italic = source.italic;
    }

    if (source.underline) {
      destination.underline = source.underline;
    }

    if (source.font) {
      destination.font = source.font;
    }

    if (source.alignment) {
      destination.alignment = source.alignment;
    }

    if (source.heading) {
      destination.heading = source.heading;
    }

    if (source.fontSize) {
      destination.fontSize = source.fontSize;
    }

    for (const auto &property : METRIC_CONTROLS) {
      const auto &value = source.metrics.*property.overrideValue;

      if (value) {
        destination.metrics.*property.overrideValue = value;
      }
    }

    destination.code = destination.code || source.code;
  }

  Properties &resolveStyle(Style &style, unsigned depth = 0) {
    requireSize(depth, MAX_RTF_DEPTH, "RTF style inheritance");

    if (style.resolution == Resolution::READY) {
      return style.effective;
    }

    if (style.resolution == Resolution::RESOLVING) {
      invalidRtf("Cyclic RTF style inheritance");
    }

    style.resolution = Resolution::RESOLVING;

    auto &styles = style.character ? characterStyles : paragraphStyles;

    if (style.parent && *style.parent != style.id) {
      if (auto found = styles.find(*style.parent); found != styles.end()) {
        style.effective = resolveStyle(found->second, depth + 1);
      }
    }

    overlay(style.effective, style.own);
    style.resolution = Resolution::READY;

    return style.effective;
  }

  void applyStyle(State &state, std::int32_t id, bool character) {
    auto &styles = character ? characterStyles : paragraphStyles;
    const auto found = styles.find(id);

    if (found == styles.end()) {
      return;
    }

    const auto &properties = resolveStyle(found->second);

    if (properties.bold) {
      state.bold = *properties.bold;
    }

    if (properties.italic) {
      state.italic = *properties.italic;
    }

    if (properties.underline) {
      state.underline = *properties.underline;
    }

    if (properties.font) {
      state.font = *properties.font;
    }

    if (properties.fontSize && !state.directFontSize) {
      state.fontSize = *properties.fontSize;
    }

    if (character) {
      state.inlineCode = properties.code;
    } else {
      state.heading = properties.heading.value_or(0);
      state.alignment = properties.alignment;
      state.preformatted = properties.code;
      // Explicit paragraph properties override style defaults regardless of
      // whether the exporter writes them before or after the style reference.
      for (std::size_t index = 0; index < METRIC_CONTROLS.size(); ++index) {
        const auto &property = METRIC_CONTROLS[index];

        if (!state.directMetrics[index]) {
          const auto &value = properties.metrics.*property.overrideValue;
          state.metrics.*property.value = value.value_or(0);
          state.authoredMetrics[index] = value.has_value();
        }
      }
    }
  }

  Font &font(std::int32_t id) {
    if (id < 0) {
      invalidRtf("Negative RTF font ID");
    }

    if (auto found = fonts.find(id); found != fonts.end()) {
      return found->second;
    }

    count(fonts.size(), "Too many RTF fonts");

    return fonts.emplace(id, Font{}).first->second;
  }

  bool geometryControl(const Token &token, State &state, Context &context) {
    const auto name = token.text;

    for (std::size_t index = 0; index < METRIC_CONTROLS.size(); ++index) {
      const auto &property = METRIC_CONTROLS[index];

      if (name != property.name) {
        continue;
      }

      const auto value = required(token);

      state.metrics.*property.value = value;

      if (context.style) {
        context.style->own.metrics.*property.overrideValue = value;
      } else {
        state.directMetrics[index] = true;
        state.authoredMetrics[index] = true;
      }

      return true;
    }

    if (name == "fs") {
      const auto value = required(token);

      state.fontSize = value > 0 ? value : DEFAULT_FONT_HALF_POINTS;

      if (context.style) {
        context.style->own.fontSize = state.fontSize;
      } else {
        state.directFontSize = true;
      }

      return true;
    }

    const bool documentPage = name == "paperw" || name == "margl" || name == "margr";
    const bool sectionPage = name == "pgwsxn" || name == "marglsxn" || name == "margrsxn";

    if (!documentPage && !sectionPage && name != "sectd") {
      return false;
    }

    if (context.capture || context.fontTable || context.style) {
      return true;
    }

    if (name == "sectd") {
      state.page = pageDefaults;

      return true;
    }

    const auto value = required(token);
    const auto member = name == "paperw" || name == "pgwsxn"    ? &PageMetrics::width
                        : name == "margl" || name == "marglsxn" ? &PageMetrics::left
                                                                : &PageMetrics::right;

    state.page.*member = value;

    if (documentPage) {
      pageDefaults.*member = value;
    }

    return true;
  }

  void control(const Token &token, State &state, Context &context) {
    if (geometryControl(token, state, context)) {
      return;
    }

    const auto name = token.text;
    const auto on = !token.parameter || *token.parameter != 0;

    if (name == "u") {
      unit(required(token), state, context);
      context.unicode->skip = state.unicodeFallback;
    } else if (name == "uc") {
      const auto count = required(token);

      if (count < 0) {
        invalidRtf("Negative RTF Unicode fallback count");
      }

      state.unicodeFallback = static_cast<std::size_t>(count);
    } else if (name == "ansicpg") {
      state.codepage = required(token);

      if (state.codepage <= 0) {
        invalidRtf("Invalid RTF ANSI codepage");
      }
    } else if (name == "ansi") {
      state.codepage = 1252;
    } else if (name == "mac" || name == "pc" || name == "pca") {
      state.codepage = name == "mac" ? 10000 : name == "pc" ? 437 : 850;
    } else if (name == "deff") {
      defaultFont = required(token);

      if (defaultFont < 0) {
        invalidRtf("Negative RTF default font ID");
      }

      state.font = defaultFont;
    } else if (name == "f") {
      state.font = required(token);

      if (state.font < 0) {
        invalidRtf("Negative RTF font ID");
      }

      if (context.fontTable) {
        font(state.font);
      }

      if (context.style) {
        context.style->own.font = state.font;
      }
    } else if (name == "fcharset" && context.fontTable) {
      const auto charset = required(token);

      if (charset < 0 || charset > 255) {
        invalidRtf("Invalid RTF font charset");
      }

      font(state.font).charset = charset;
    } else if (name == "cpg" && context.fontTable) {
      const auto codepage = required(token);

      if (codepage <= 0) {
        invalidRtf("Invalid RTF font codepage");
      }

      font(state.font).codepage = codepage;
    } else if (name == "b" || name == "i" || name == "ul" || name == "ulnone") {
      if (name == "b") {
        state.bold = on;

        if (context.style) {
          context.style->own.bold = on;
        }
      } else if (name == "i") {
        state.italic = on;

        if (context.style) {
          context.style->own.italic = on;
        }
      } else {
        state.underline = name != "ulnone" && on;

        if (context.style) {
          context.style->own.underline = state.underline;
        }
      }
    } else if (name == "v" || name == "deleted") {
      (name == "v" ? state.hidden : state.deleted) = on;
    } else if (name == "ql" || name == "qc" || name == "qr" || name == "qj") {
      state.alignment = name == "qc"   ? Alignment::CENTER
                        : name == "qr" ? Alignment::RIGHT
                        : name == "qj" ? Alignment::JUSTIFY
                                       : Alignment::LEFT;

      if (context.style) {
        context.style->own.alignment = state.alignment;
      }
    } else if (name == "outlinelevel") {
      const auto level = required(token);

      if (level < 0 || level > 9) {
        invalidRtf("Invalid RTF outline level");
      }

      state.heading = level < 9 ? static_cast<unsigned>(level + 1) : 0;

      if (context.style) {
        context.style->own.heading = state.heading;
      }
    } else if (name == "s" || name == "cs") {
      const auto id = required(token);

      if (context.style) {
        context.style->id = id;
        context.style->character = name == "cs";
      } else {
        applyStyle(state, id, name == "cs");
      }
    } else if (name == "sbasedon" && context.style) {
      context.style->parent = required(token);
    } else if (name == "plain") {
      state.bold = false;
      state.italic = false;
      state.underline = false;
      state.inlineCode = false;
      state.hidden = false;
      state.deleted = false;
      state.font = defaultFont;
      state.fontSize = DEFAULT_FONT_HALF_POINTS;
      state.directFontSize = false;
    } else if (name == "pard") {
      state.heading = 0;
      state.alignment.reset();
      state.preformatted = false;
      state.metrics = {};
      state.directMetrics = {};
      state.authoredMetrics = {};
    } else if (name == "par" || name == "line" || name == "row") {
      completeUnicode(*context.unicode);

      if (context.capture) {
        emit(" ", state, context);
      } else if (state.preformatted && name == "line") {
        emit("\n", state, context);
      } else if (!context.fontTable && !state.hidden && !state.deleted) {
        flushParagraph();
      }
    } else if (name == "tab" || name == "cell" || name == "nestcell") {
      completeUnicode(*context.unicode);
      emit(name == "tab" ? (state.preformatted ? "\t" : " ") : " | ", state, context);
    } else if (name == "emdash" || name == "endash" || name == "bullet" || name == "lquote" || name == "rquote" ||
               name == "ldblquote" || name == "rdblquote" || name == "enspace" || name == "emspace") {
      completeUnicode(*context.unicode);

      const auto cp = name == "emdash"      ? 0x2014u
                      : name == "endash"    ? 0x2013u
                      : name == "bullet"    ? 0x2022u
                      : name == "lquote"    ? 0x2018u
                      : name == "rquote"    ? 0x2019u
                      : name == "ldblquote" ? 0x201cu
                      : name == "rdblquote" ? 0x201du
                      : name == "enspace"   ? 0x2002u
                                            : 0x2003u;

      scalar(cp, state, context);
    }
  }

  static bool ignoredDestination(std::string_view name) {
    constexpr std::array<std::string_view, 26> NAMES = {
      "colortbl",  "filetbl",   "listtable",          "listoverridetable", "revtbl",    "rsidtbl",
      "generator", "themedata", "colorschememapping", "xmlnstbl",          "docvar",    "object",
      "objdata",   "datastore", "annotation",         "atnauthor",         "atnid",     "atnref",
      "atndate",   "bkmkend",   "latentstyles",       "protusertbl",       "userprops", "fldinst",
      "xe",        "tc"};

    return name.starts_with("header") || name.starts_with("footer") || std::ranges::find(NAMES, name) != NAMES.end();
  }

  std::string capture(const Group &group, State state, Style *style = nullptr) {
    std::string result;
    UnicodeState unicode;
    Context context{&unicode, &result, style};

    renderRange(group, state, context, 0);
    completeUnicode(unicode);

    return result;
  }

  void stylesheet(const Group &group, State state) {
    auto position = group.body;

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind != Kind::OPEN) {
        continue;
      }

      const auto &definition = groups.at(token.start);

      position = definition.close + 1;

      if (definition.destination != "s" && definition.destination != "cs") {
        continue;
      }

      Style style;
      auto name = capture(definition, state, &style);

      while (!name.empty() && (space(name.back()) || name.back() == ';')) {
        name.pop_back();
      }

      if (const auto start = name.find_first_not_of(" \t"); start != std::string::npos && start != 0) {
        name.erase(0, start);
      }

      if (name.size() <= MAX_STYLE_NAME_PROBE_BYTES) {
        std::ranges::transform(name, name.begin(), [](unsigned char ch) {
          return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 'a' - 'A') : static_cast<char>(ch);
        });
        style.own.code = name == "code" || name == "source" || name == "source code" || name == "preformatted" ||
                         name == "preformatted text" || name == "verbatim";

        if (!style.own.heading && (name.starts_with("heading ") || name.starts_with("heading")) && !name.empty() &&
            name.back() >= '1' && name.back() <= '9') {
          style.own.heading = static_cast<unsigned>(name.back() - '0');
        }
      }

      auto &styles = style.character ? characterStyles : paragraphStyles;

      count(styles.size(), "Too many RTF styles");

      if (!styles.emplace(style.id, std::move(style)).second) {
        invalidRtf("Duplicate RTF style ID");
      }
    }

    for (auto *styles : {&paragraphStyles, &characterStyles}) {
      for (auto &[id, style] : *styles) {
        resolveStyle(style);
      }
    }
  }

  void information(const Group &group, State state) {
    auto position = group.body;

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind != Kind::OPEN) {
        continue;
      }

      const auto &part = groups.at(token.start);

      position = part.close + 1;

      if (part.destination == "title") {
        document.title = capture(part, state);
      } else if (part.destination == "author") {
        document.author = capture(part, state);
      }
    }
  }

  static bool equalAscii(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
      return false;
    }

    for (std::size_t index = 0; index < left.size(); ++index) {
      const auto ch = static_cast<unsigned char>(left[index]);
      const auto lower = ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;

      if (lower != static_cast<unsigned char>(right[index])) {
        return false;
      }
    }

    return true;
  }

  std::string fieldTarget(std::string_view instruction) {
    std::size_t position{};
    const auto argument = [&]() -> std::string_view {
      while (position < instruction.size() && space(instruction[position])) {
        ++position;
      }

      if (position == instruction.size()) {
        return {};
      }

      if (instruction[position] == '"') {
        const auto start = ++position;

        while (position < instruction.size()) {
          const auto ch = instruction[position];

          if (ch == '\\' && position + 1 < instruction.size() &&
              (instruction[position + 1] == '"' || instruction[position + 1] == '\\')) {
            position += 2;

            continue;
          }

          if (ch == '"') {
            const auto end = position++;

            return instruction.substr(start, end - start);
          }

          ++position;
        }

        invalidRtf("Unterminated quoted RTF field argument");
      }

      const auto start = position;

      while (position < instruction.size() && !space(instruction[position])) {
        ++position;
      }

      return instruction.substr(start, position - start);
    };

    if (!equalAscii(argument(), "hyperlink")) {
      return {};
    }

    std::string_view base;
    std::string_view bookmark;

    while (position < instruction.size()) {
      const auto value = argument();

      if (equalAscii(value, "\\l")) {
        bookmark = argument();
      } else if (equalAscii(value, "\\o") || equalAscii(value, "\\t")) {
        argument();
      } else if (equalAscii(value, "\\n") || value.empty()) {
        continue;
      } else if (value.starts_with('\\')) {
        return {};
      } else {
        base = value;
      }
    }

    // Raw RTF bookmark names are not URI fragments and must not be decoded.
    if (bookmark.empty()) {
      return {};
    }

    chargeAuxiliary(bookmark.size());
    chargeAuxiliary(1);

    std::string target = "#";

    target.reserve(bookmark.size() + 1);

    for (std::size_t index = 0; index < bookmark.size(); ++index) {
      if (bookmark[index] == '\\' && index + 1 < bookmark.size() &&
          (bookmark[index + 1] == '"' || bookmark[index + 1] == '\\')) {
        ++index;
      }

      target += bookmark[index];
    }

    if (base.empty()) {
      return target;
    }

    const auto separator = target.find('#', 1);

    if ((!base.starts_with("http://") && !base.starts_with("https://")) || separator == std::string::npos ||
        separator == 1 || separator + 1 == target.size() || target.find('#', separator + 1) != std::string::npos) {
      return {};
    }

    count(exportedLinks.size(), "Too many RTF exported hyperlinks");
    chargeAuxiliary(base.size());

    ExportedLink candidate;

    candidate.base = base;
    candidate.target = std::move(target);
    candidate.marker = "reader:rtf:export:" + std::to_string(exportedLinks.size());
    chargeAuxiliary(candidate.marker.size());
    chargeAuxiliary(candidate.marker.size());
    exportedMarkers.emplace(candidate.marker, exportedLinks.size());
    exportedLinks.push_back(std::move(candidate));

    return exportedLinks.back().marker;
  }

  void resolveExportedLinks() {
    if (exportedLinks.empty()) {
      return;
    }

    std::vector<std::size_t> sections;

    sections.reserve(bookmarks.size());

    for (const auto &bookmark : bookmarks) {
      event();
      sections.push_back(document.anchors.at(bookmark));
    }

    std::ranges::sort(sections);
    sections.erase(std::unique(sections.begin(), sections.end()), sections.end());

    for (std::size_t index = 0; index < document.blocks.size(); ++index) {
      event();

      const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index]);

      if (!paragraph) {
        continue;
      }

      for (const auto &span : paragraph->spans) {
        event();

        const auto marker = exportedMarkers.find(span.link);

        if (marker == exportedMarkers.end()) {
          continue;
        }

        auto &candidate = exportedLinks[marker->second];
        const auto section = std::upper_bound(sections.begin(), sections.end(), index);

        if (!candidate.sourceBlock && section != sections.begin()) {
          candidate.sourceBlock = *std::prev(section);
        }
      }
    }

    // A reciprocal graph can identify an exported origin without a source URL.
    // Only coincident authored compound aliases participate; this is deliberately
    // narrower than resolving arbitrary external hyperlinks against local IDs.
    struct Edge {
      std::size_t origin;
      std::size_t source;
      std::size_t target;

      bool operator==(const Edge &) const = default;
    };

    struct EdgeHash {
      std::size_t operator()(const Edge &edge) const {
        auto value = std::hash<std::size_t>{}(edge.origin);

        value ^= std::hash<std::size_t>{}(edge.source) + (value << 6) + (value >> 2);
        value ^= std::hash<std::size_t>{}(edge.target) + (value << 6) + (value >> 2);

        return value;
      }
    };

    std::unordered_map<std::string_view, std::size_t> origins;
    std::unordered_set<Edge, EdgeHash> edges;
    std::unordered_set<std::size_t> inferredOrigins;

    for (auto &candidate : exportedLinks) {
      event();

      if (bookmarks.contains(candidate.target)) {
        continue;
      }

      const auto separator = candidate.target.find('#', 1);
      const auto first = std::string_view(candidate.target).substr(0, separator);
      const auto second = std::string_view(candidate.target).substr(separator);

      chargeAuxiliary(first.size());
      chargeAuxiliary(second.size());

      const std::string secondKey(second);
      const auto left = document.anchors.find(std::string(first));
      const auto right = document.anchors.find(secondKey);

      if (left == document.anchors.end() || right == document.anchors.end() || !bookmarks.contains(left->first) ||
          !bookmarks.contains(right->first) || left->second != right->second) {
        continue;
      }

      candidate.targetBlock = right->second;

      const auto origin = origins.try_emplace(candidate.base, origins.size()).first;

      candidate.origin = origin->second;

      if (candidate.sourceBlock && *candidate.sourceBlock != *candidate.targetBlock) {
        edges.insert({candidate.origin, *candidate.sourceBlock, *candidate.targetBlock});
      }
    }

    for (const auto &edge : edges) {
      event();

      if (edges.contains({edge.origin, edge.target, edge.source})) {
        inferredOrigins.insert(edge.origin);
      }
    }

    auto modelBytes = documentTextBytes(document, limits.maxExpandedBytes);

    for (auto &block : document.blocks) {
      event();

      auto *paragraph = std::get_if<Paragraph>(&block);

      if (!paragraph) {
        continue;
      }

      for (auto &span : paragraph->spans) {
        event();

        const auto marker = exportedMarkers.find(span.link);

        if (marker == exportedMarkers.end()) {
          continue;
        }

        const auto &candidate = exportedLinks[marker->second];

        if (candidate.targetBlock && inferredOrigins.contains(candidate.origin)) {
          const auto target = std::string_view(candidate.target).substr(candidate.target.find('#', 1));

          if (target.size() > span.link.size()) {
            const auto growth = target.size() - span.link.size();

            if (growth > limits.maxExpandedBytes - modelBytes) {
              throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF resolved links exceed the expanded-content limit");
            }

            modelBytes += growth;
          } else {
            modelBytes -= span.link.size() - target.size();
          }

          chargeAuxiliary(target.size());
          span.link = target;
        } else {
          modelBytes -= span.link.size();
          span.link.clear();
        }
      }
    }
  }

  void field(const Group &group, State state, Context context, unsigned depth) {
    const Group *instruction{};
    const Group *result{};
    auto position = group.body;

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind != Kind::OPEN) {
        continue;
      }

      const auto &part = groups.at(token.start);

      position = part.close + 1;

      if (part.destination == "fldinst") {
        instruction = &part;
      } else if (part.destination == "fldrslt") {
        result = &part;
      }
    }

    if (!result) {
      return;
    }

    const auto text = instruction ? capture(*instruction, state) : std::string{};
    const auto target = fieldTarget(text);

    context.link = target;
    renderRange(*result, state, context, depth + 1);
  }

  void unicodeAlternative(const Group &group, State state, Context context, unsigned depth) {
    auto position = group.body;
    std::vector<const Group *> alternatives;

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind == Kind::OPEN) {
        if (alternatives.size() >= 2) {
          invalidRtf("RTF upr has too many alternatives");
        }

        const auto &part = groups.at(token.start);

        alternatives.push_back(&part);
        position = part.close + 1;
      }
    }

    if (alternatives.size() != 2 || alternatives.back()->destination != "ud") {
      invalidRtf("RTF upr has no Unicode alternative");
    }

    renderRange(*alternatives.back(), state, context, depth + 1);
  }

  Picture picture(const Group &group) {
    Picture result;
    auto position = group.body;
    bool half{};

    const auto addBytes = [&](std::size_t count) {
      if (count > limits.maxImageBytes - result.size) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF picture exceeds the encoded image limit");
      }

      result.size += count;
    };

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind == Kind::OPEN) {
        // blipuid and other nested metadata are not picture payload bytes.
        position = groups.at(token.start).close + 1;

        continue;
      }

      if (token.kind == Kind::CONTROL) {
        if (token.text == "pngblip") {
          result.type = PictureType::PNG;
        } else if (token.text == "jpegblip") {
          result.type = PictureType::JPEG;
        }

        continue;
      }

      if (result.type == PictureType::UNSUPPORTED) {
        continue;
      }

      if (token.kind != Kind::TEXT && token.kind != Kind::BINARY && token.kind != Kind::BYTE) {
        if (token.kind != Kind::END) {
          invalidRtf("Unexpected token in RTF picture payload");
        }

        continue;
      }

      if (token.kind == Kind::BINARY) {
        if (half) {
          invalidRtf("RTF picture binary data follows an incomplete hex byte");
        }

        addBytes(token.text.size());
      } else {
        for (const auto ch : token.text) {
          if (space(ch)) {
            continue;
          }

          if (hexDigit(ch) < 0) {
            invalidRtf("RTF picture contains a non-hexadecimal payload character");
          }

          half = !half;

          if (!half) {
            addBytes(1);
          }
        }
      }

      count(payloadSlices, "Too many deferred RTF picture slices");
      ++payloadSlices;
      result.payload.push_back({token.text, token.kind == Kind::BINARY});
    }

    if (result.type != PictureType::UNSUPPORTED && (half || result.size == 0)) {
      invalidRtf("RTF picture has an incomplete or empty payload");
    }

    return result;
  }

  std::optional<Picture> wrapperPicture(const Group &group, unsigned depth) {
    requireSize(depth, MAX_RTF_DEPTH, "RTF picture wrapper nesting");

    auto position = group.body;

    while (position < group.close) {
      const auto token = next(position, group.close);

      if (token.kind != Kind::OPEN) {
        continue;
      }

      const auto &part = groups.at(token.start);

      position = part.close + 1;

      if (part.destination == "pict") {
        auto value = picture(part);

        if (value.type != PictureType::UNSUPPORTED) {
          return value;
        }
      } else if (!ignoredDestination(part.destination) && (!part.starred || part.destination == "shppict")) {
        if (auto nested = wrapperPicture(part, depth + 1)) {
          return nested;
        }
      }
    }

    return {};
  }

  void emitPicture(Picture picture) {
    count(pictures.size(), "Too many RTF pictures");
    flushParagraph();
    picture.key = "reader:rtf-image:" + std::to_string(pictures.size());
    chargeAuxiliary(picture.key.size());
    writer.image(picture.key, "[Image]");
    pictures.push_back(std::move(picture));
  }

  void unsupportedPicture(const State &state, Context &context) {
    emit("[Unsupported RTF picture]", state, context);
  }

  void renderGroup(const Group &group, State state, Context context, unsigned depth, bool force = false) {
    requireSize(depth, MAX_RTF_DEPTH, "RTF semantic nesting");
    context.unicode->skip = 0;

    const auto destination = group.destination;
    const bool nontext =
      destination == "pict" || destination == "footnote" || destination == "shppict" || destination == "nonshppict";

    if (!force && nontext && (state.hidden || state.deleted || context.capture || context.fontTable)) {
      return;
    }

    if (!force && destination == "fonttbl") {
      context.fontTable = true;
      renderRange(group, state, context, depth);
    } else if (!force && destination == "stylesheet") {
      stylesheet(group, state);
    } else if (!force && destination == "info") {
      information(group, state);
    } else if (!force && destination == "upr") {
      unicodeAlternative(group, state, context, depth);
    } else if (!force && (destination == "listtext" || destination == "pntext")) {
      std::string marker;
      UnicodeState markerUnicode;
      bool substituted{};
      Context markerContext{&markerUnicode, &marker};

      markerContext.markerFallback = &substituted;
      renderRange(group, state, markerContext, depth);
      completeUnicode(markerUnicode);

      if (!marker.empty()) {
        completeUnicode(*context.unicode);
        emit(marker, state, context);
      }
    } else if (!force && destination == "field") {
      field(group, state, context, depth);
    } else if (!force && destination == "bkmkstart" && !context.capture && !context.fontTable) {
      auto name = capture(group, state);

      if (name.empty()) {
        invalidRtf("Empty RTF bookmark name");
      }

      count(bookmarks.size(), "Too many RTF bookmarks");
      chargeAuxiliary(name.size());
      chargeAuxiliary(1);

      auto target = "#" + name;

      if (!bookmarks.insert(target).second) {
        invalidRtf("Duplicate RTF bookmark name");
      }

      writer.anchor(std::move(target));
    } else if (!force && destination == "footnote" && !context.capture && !context.fontTable) {
      if (context.note) {
        invalidRtf("Nested RTF footnotes/endnotes are unsupported");
      }

      count(notes.size(), "Too many RTF notes");
      completeUnicode(*context.unicode);

      const auto number = notes.size() + 1;

      writer.anchor("reader:rtf:ref:" + std::to_string(number));
      notes.push_back({group.start, state, number});

      const auto target = "reader:rtf:note:" + std::to_string(number);
      Context referenceContext = context;

      referenceContext.link = target;
      emit("[" + std::to_string(number) + "]", state, referenceContext);
    } else if (!force && destination == "pict" && !context.capture && !context.fontTable) {
      auto value = picture(group);

      if (value.type == PictureType::UNSUPPORTED) {
        unsupportedPicture(state, context);
      } else {
        emitPicture(std::move(value));
      }
    } else if (!force && (ignoredDestination(destination) ||
                          (group.starred && destination != "ud" && destination != "shppict"))) {
      return;
    } else {
      renderRange(group, state, context, depth);
    }

    context.unicode->skip = 0;
  }

  void renderRange(const Group &group, State state, Context context, unsigned depth) {
    requireSize(depth, MAX_RTF_DEPTH, "RTF semantic nesting");

    auto position = group.body;
    Alternative alternative{Alternative::NONE};

    while (position < group.close) {
      auto token = next(position, group.close);

      if (token.kind == Kind::OPEN) {
        context.unicode->skip = 0;

        const auto &child = groups.at(token.start);

        position = child.close + 1;

        if (!context.capture && !context.fontTable && !state.hidden && !state.deleted &&
            (child.destination == "shppict" || child.destination == "nonshppict")) {
          if (child.destination == "nonshppict" && alternative == Alternative::PRIMARY_EMITTED) {
            alternative = Alternative::NONE;

            continue;
          }

          if (child.destination == "shppict" && alternative == Alternative::PRIMARY_UNSUPPORTED) {
            unsupportedPicture(state, context);
          }

          auto value = wrapperPicture(child, depth + 1);

          if (value) {
            emitPicture(std::move(*value));
            alternative = child.destination == "shppict" ? Alternative::PRIMARY_EMITTED : Alternative::NONE;
          } else if (child.destination == "shppict") {
            alternative = Alternative::PRIMARY_UNSUPPORTED;
          } else {
            unsupportedPicture(state, context);
            alternative = Alternative::NONE;
          }

          continue;
        }

        renderGroup(child, state, context, depth + 1);

        continue;
      }

      if (token.kind == Kind::END) {
        break;
      }

      if (context.unicode->skip != 0) {
        if (token.kind == Kind::TEXT) {
          const auto skipped = std::min(token.text.size(), context.unicode->skip);

          context.unicode->skip -= skipped;
          token.text.remove_prefix(skipped);

          if (token.text.empty()) {
            continue;
          }
        } else {
          --context.unicode->skip;

          continue;
        }
      }

      if (token.kind == Kind::TEXT) {
        legacy(token.text, state, context);
      } else if (token.kind == Kind::BYTE) {
        const char byte = static_cast<char>(token.symbol);

        legacy(std::string_view(&byte, 1), state, context);
      } else if (token.kind == Kind::CONTROL) {
        control(token, state, context);
      } else if (token.kind == Kind::SYMBOL) {
        if (token.symbol == '\\' || token.symbol == '{' || token.symbol == '}') {
          const char ch = static_cast<char>(token.symbol);

          legacy(std::string_view(&ch, 1), state, context);
        } else if (token.symbol == '~' || token.symbol == '_' || token.symbol == '-') {
          completeUnicode(*context.unicode);
          scalar(token.symbol == '~' ? 0xa0u : token.symbol == '_' ? 0x2011u : 0xadu, state, context);
        }
      }
    }

    if (alternative == Alternative::PRIMARY_UNSUPPORTED) {
      unsupportedPicture(state, context);
    }

    context.unicode->skip = 0;
  }

  void admitPictures() {
    auto retained = documentTextBytes(document, limits.maxExpandedBytes);

    for (const auto &picture : pictures) {
      if (picture.key.size() > limits.maxExpandedBytes - retained) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF resource identifiers exceed the expanded-content limit");
      }

      retained += picture.key.size();

      const std::size_t mediaBytes =
        picture.type == PictureType::PNG ? std::string_view("image/png").size() : std::string_view("image/jpeg").size();

      if (mediaBytes > limits.maxExpandedBytes - retained) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF resource media types exceed the expanded-content limit");
      }

      retained += mediaBytes;
    }

    auto used = std::max(input.size(), retained);

    // Admit every final text/identifier and every encoded payload before the
    // first picture allocation. No parser/input view escapes this function.
    for (const auto &picture : pictures) {
      if (picture.size > limits.maxExpandedBytes - used) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "RTF pictures exceed the expanded-content limit");
      }

      used += picture.size;
    }

    for (const auto &picture : pictures) {
      Resource resource;

      resource.mediaType = picture.type == PictureType::PNG ? "image/png" : "image/jpeg";
      resource.bytes.resize(picture.size);

      std::size_t offset{};
      int high = -1;

      for (const auto &part : picture.payload) {
        if (part.binary) {
          std::copy(part.bytes.begin(), part.bytes.end(), resource.bytes.begin() + static_cast<std::ptrdiff_t>(offset));
          offset += part.bytes.size();
        } else {
          for (const auto ch : part.bytes) {
            if (space(ch)) {
              continue;
            }

            const auto digit = hexDigit(ch);

            if (high < 0) {
              high = digit;
            } else {
              resource.bytes[offset++] = static_cast<std::uint8_t>(high * 16 + digit);
              high = -1;
            }
          }
        }
      }

      if (offset != picture.size || high >= 0) {
        invalidRtf("RTF picture payload changed after admission");
      }

      document.resources.emplace(picture.key, std::move(resource));
    }
  }
};
} // namespace

unsigned char decodeRtfHexByte(std::string_view digits) {
  if (digits.size() != 2) {
    invalidRtf("Invalid or truncated RTF hex escape");
  }

  const auto high = hexDigit(digits[0]);
  const auto low = hexDigit(digits[1]);

  if (high < 0 || low < 0) {
    invalidRtf("Invalid or truncated RTF hex escape");
  }

  return static_cast<unsigned char>(high * 16 + low);
}

Document loadRtf(std::span<const std::uint8_t> bytes, const Limits &limits) {
  return Rtf(bytes, limits).load();
}
} // namespace reader::formats
