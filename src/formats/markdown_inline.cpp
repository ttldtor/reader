// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markdown_events.hpp"
#include "markdown_unicode.hpp"
#include "parse_budget.hpp"

#include <algorithm>
#include <array>
#include <memory_resource>
#include <utility>
#include <vector>

namespace reader::formats::markdown {
namespace {
using View = std::string_view;

constexpr std::size_t MAX_LABEL_CHARS = 999;
constexpr std::size_t MAX_LABEL_BYTES = 4 * MAX_LABEL_CHARS;
constexpr std::size_t MAX_ENTITY_BYTES = 64;
constexpr std::size_t MAX_SCHEME_LENGTH = 32;

bool alpha(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool digit(char ch) {
  return ch >= '0' && ch <= '9';
}

bool punctuation(char ch) {
  return (ch >= '!' && ch <= '/') || (ch >= ':' && ch <= '@') || (ch >= '[' && ch <= '\x60') ||
         (ch >= '{' && ch <= '~');
}

bool space(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
}

bool escaped(View input, std::size_t position) {
  return input[position] == '\\' && position + 1 < input.size() && punctuation(input[position + 1]);
}

// The block reader supplies validated UTF-8. Keep lookbehind within the current inline buffer.
char32_t scalar(View input, std::size_t &position) {
  const auto lead = static_cast<unsigned char>(input[position++]);

  if (lead < 128) {
    return lead;
  }

  char32_t result = lead & (lead < 0xe0 ? 31 : lead < 0xf0 ? 15 : 7);

  while (position < input.size() && (input[position] & 0xc0) == 0x80) {
    result = (result << 6) | (input[position++] & 63);
  }

  return result;
}

enum class Neighbor {
  SPACE,
  PUNCTUATION,
  OTHER
};

Neighbor neighbor(View input, std::size_t position) {
  if (position == input.size()) {
    return Neighbor::SPACE;
  }

  while (position && (input[position] & 0xc0) == 0x80) {
    --position;
  }

  const auto ch = scalar(input, position);

  if (ch < 128) {
    const auto byte = static_cast<char>(ch);

    return space(byte) ? Neighbor::SPACE : punctuation(byte) ? Neighbor::PUNCTUATION : Neighbor::OTHER;
  }

  if (ch == 0xa0 || ch == 0x1680 || (ch >= 0x2000 && ch <= 0x200a) || ch == 0x202f || ch == 0x205f || ch == 0x3000) {
    return Neighbor::SPACE;
  }

  const auto &ranges = unicode::PUNCTUATION_OR_SYMBOL;
  const auto found = std::ranges::lower_bound(ranges, ch, {}, &unicode::Range::last);

  return found != std::end(ranges) && found->first <= ch ? Neighbor::PUNCTUATION : Neighbor::OTHER;
}

bool flanking(Neighbor before, Neighbor after) {
  return after != Neighbor::SPACE && (after != Neighbor::PUNCTUATION || before != Neighbor::OTHER);
}

bool validLabel(View label) {
  if (label.empty() || label.size() > MAX_LABEL_BYTES) {
    return false;
  }

  std::size_t count{};

  for (std::size_t i = 0; i < label.size(); ++i) {
    if (label[i] == '[' || label[i] == ']') {
      return false;
    }

    if (escaped(label, i)) {
      ++i;
      ++count;
    }

    count += (label[i] & 0xc0) != 0x80;
  }

  return count <= MAX_LABEL_CHARS;
}

bool uri(View text) {
  const auto colon = text.find(':');

  if (colon < 2 || colon > MAX_SCHEME_LENGTH || !alpha(text.front())) {
    return false;
  }

  return std::ranges::all_of(text.substr(1, colon - 1), [](char c) {
    return alpha(c) || digit(c) || c == '+' || c == '-' || c == '.';
  });
}

bool email(View text) {
  const auto at = text.find('@');

  if (at == View::npos || !at || at + 1 == text.size()) {
    return false;
  }

  for (const auto ch : text.substr(0, at)) {
    if (!alpha(ch) && !digit(ch) && View("!#$%&'*+/=?^_\x60{|}~.-").find(ch) == View::npos) {
      return false;
    }
  }

  std::size_t length{};
  bool hyphen{};

  for (const auto ch : text.substr(at + 1)) {
    if (ch == '.') {
      if (!length || hyphen) {
        return false;
      }
      length = 0;
      continue;
    }

    hyphen = ch == '-';

    if ((!alpha(ch) && !digit(ch) && !(length && hyphen)) || ++length > 63) {
      return false;
    }
  }

  return length && !hyphen;
}

std::size_t entityLength(View input) {
  const auto candidate = input.substr(0, MAX_ENTITY_BYTES);
  std::size_t pos = 1;
  const bool numeric = candidate.starts_with("&#");
  const bool hex = numeric && candidate.size() > 2 && (candidate[2] == 'x' || candidate[2] == 'X');

  if (numeric) {
    pos = hex ? 3 : 2;
  }

  const auto start = pos;

  for (; pos < candidate.size(); ++pos) {
    const auto ch = candidate[pos];

    if (ch == ';') {
      const auto maxDigits = hex ? 6u : 7u;
      return pos > start && (!numeric || pos - start <= maxDigits) ? pos + 1 : 0;
    }

    if (digit(ch) || (!numeric && alpha(ch)) || (hex && ((ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')))) {
      continue;
    }

    break;
  }

  return 0;
}

// Bound all live delimiter, bracket and event storage, including vector reallocation.
class Scratch final : public std::pmr::memory_resource {
public:
  explicit Scratch(std::size_t bytes) : available(bytes) {
  }

private:
  std::size_t available;

  void *do_allocate(std::size_t bytes, std::size_t alignment) override {
    if (bytes > available) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown inline storage exceeds the configured limit");
    }

    auto *result = std::pmr::new_delete_resource()->allocate(bytes, alignment);
    available -= bytes;

    return result;
  }

  void do_deallocate(void *p, std::size_t bytes, std::size_t alignment) override {
    std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
    available += bytes;
  }

  bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override {
    return this == &other;
  }
};

struct Target {
  View destination;
  std::size_t end;
};

class Destination {
public:
  Destination(View input, std::size_t start, ParseBudget &work) : input(input), pos(start), work(work) {
  }

  std::optional<Target> parse() {
    skipSpace();
    const bool angled = at('<');

    if (angled) {
      ++pos;
    }

    const auto start = pos;
    unsigned depth{};

    while (pos < input.size()) {
      work.charge();

      if (escaped(input, pos)) {
        pos += 2;
        continue;
      }

      if (angled) {
        if (at('<') || at('\n')) {
          return {};
        }
        if (at('>')) {
          break;
        }
      } else if (at('(')) {
        ++depth;
      } else if (at(')')) {
        if (!depth) {
          break;
        }
        --depth;
      } else if (static_cast<unsigned char>(input[pos]) <= 32 || input[pos] == 127) {
        break;
      }

      ++pos;
    }

    if (depth || (angled && !at('>'))) {
      return {};
    }

    const auto url = input.substr(start, pos - start);

    if (angled) {
      ++pos;
    }

    if (skipSpace() && (at('"') || at('\'') || at('('))) {
      const auto closing = at('(') ? ')' : input[pos];
      ++pos;

      while (pos < input.size() && !at(closing)) {
        work.charge();
        if (closing == ')' && at('(')) {
          return {};
        }
        pos += escaped(input, pos) ? 2 : 1;
      }

      if (!at(closing)) {
        return {};
      }
      ++pos;
      skipSpace();
    }

    if (!at(')')) {
      return {};
    }

    return Target{url, pos + 1};
  }

private:
  View input;
  std::size_t pos;
  ParseBudget &work;

  bool at(char ch) const {
    return pos < input.size() && input[pos] == ch;
  }

  bool skipSpace() {
    const auto start = pos;

    while (pos < input.size() && space(input[pos])) {
      work.charge();
      ++pos;
    }

    return start != pos;
  }
};

// Resolve links before emphasis. A successfully closed label fences its delimiters.
// Unmatched syntax has no event and is emitted with the surrounding prose.
struct Delimiter {
  std::size_t start;
  std::size_t length;
  char ch;
  bool opens;
  bool closes;
  std::size_t available{};
};

struct Bracket {
  std::size_t start;
  std::size_t delimiterBase;
  bool image;
};

enum class Action {
  OPEN,
  CLOSE,
  CODE,
  URI,
  EMAIL,
  NOTE
};

struct Event {
  std::size_t start;
  std::size_t end;
  Action action;
  SpanKind kind;
  SpanInfo info{};
};

class InlineParser {
public:
  InlineParser(View input, Sink &sink, const InlineContext &context, unsigned nesting)
      : input(input), sink(sink), context(context), work(context.work), depth(nesting),
        scratch(context.maxScratchBytes) {
  }

  void run() {
    work.charge(input.size());
    scan();
    matchEmphasis(0);
    std::ranges::sort(events, {}, &Event::start);

    std::size_t start{};

    for (const auto &event : events) {
      prose(input.substr(start, event.start - start));
      emit(event);
      start = event.end;
    }

    prose(input.substr(start));
  }

private:
  View input;
  Sink &sink;
  const InlineContext &context;
  ParseBudget &work;
  unsigned depth;
  Scratch scratch;
  std::pmr::vector<Delimiter> delimiters{&scratch};
  std::pmr::vector<Bracket> brackets{&scratch};
  std::pmr::vector<Event> events{&scratch};
  std::pmr::vector<std::size_t> openers{&scratch};
  using TickRun = std::pair<std::size_t, std::size_t>;
  std::pmr::vector<TickRun> ticks{&scratch};
  std::size_t lastLinkEnd{};

  void scan() {
    for (std::size_t at = 0; at < input.size();) {
      const auto ch = input[at];

      if (escaped(input, at)) {
        at += 2;
      } else if (ch == '`') {
        at = code(at);
      } else if (ch == '<') {
        at = autolink(at);
      } else if (ch == '*' || ch == '_') {
        at = delimiter(at);
      } else if (ch == '!' && input.substr(at).starts_with("![")) {
        brackets.push_back({at, delimiters.size(), true});
        at += 2;
      } else if (ch == '[') {
        if (const auto after = footnote(at)) {
          at = *after;
        } else {
          brackets.push_back({at, delimiters.size(), false});
          ++at;
        }
      } else if (ch == ']' && !brackets.empty()) {
        at = closeBracket(at);
      } else {
        ++at;
      }
    }
  }

  std::size_t runEnd(std::size_t start) {
    auto end = start + 1;

    while (end < input.size() && input[end] == input[start]) {
      ++end;
    }

    work.charge(end - start);

    return end;
  }

  std::size_t code(std::size_t at) {
    const auto start = runEnd(at);
    const auto width = start - at;

    // Index raw closing runs once. A backslash inside a code span does not escape its closer.
    if (ticks.empty()) {
      work.charge(input.size() - at);
      for (auto pos = at; pos != View::npos;) {
        const auto end = runEnd(pos);
        ticks.emplace_back(end - pos, pos);
        pos = input.find('`', end);
      }
      std::ranges::sort(ticks);
    }
    const auto found = std::ranges::lower_bound(ticks, TickRun{width, start});
    if (found == ticks.end() || found->first != width) {
      return start;
    }
    const auto close = found->second;
    auto body = input.substr(start, close - start);
    const auto padding = [](char ch) {
      return ch == ' ' || ch == '\n';
    };

    if (body.size() >= 2 && padding(body.front()) && padding(body.back()) &&
        body.find_first_not_of(" \n") != View::npos) {
      body.remove_prefix(1);
      body.remove_suffix(1);
    }

    const auto end = close + width;
    events.push_back({at, end, Action::CODE, SpanKind::CODE, {body}});
    return end;
  }

  std::size_t autolink(std::size_t at) {
    auto end = at + 1;

    while (end < input.size() && input[end] != '>') {
      work.charge();
      const auto ch = static_cast<unsigned char>(input[end]);

      if (ch <= 32 || ch == '<' || ch == 127) {
        return at + 1;
      }
      ++end;
    }

    if (end == input.size()) {
      return at + 1;
    }

    const auto body = input.substr(at + 1, end - at - 1);
    const bool isUri = uri(body);

    if (!isUri && !email(body)) {
      return at + 1;
    }

    events.push_back({at, end + 1, isUri ? Action::URI : Action::EMAIL, SpanKind::LINK, {body}});
    lastLinkEnd = end + 1;

    return lastLinkEnd;
  }

  std::optional<std::size_t> footnote(std::size_t at) {
    if (!context.footnote || !input.substr(at).starts_with("[^")) {
      return {};
    }

    const auto tail = input.substr(at + 2, MAX_LABEL_BYTES + 1);
    const auto end = tail.find_first_of("[]\n");
    work.charge(end == View::npos ? tail.size() : end);

    if (end == View::npos || !end || tail[end] != ']') {
      return {};
    }

    const auto note = context.footnote(tail.substr(0, end));

    if (!note) {
      return {};
    }

    const auto after = at + end + 3;
    events.push_back({at, after, Action::NOTE, SpanKind::FOOTNOTE_REFERENCE, {{}, note->id, note->referenceIndex}});

    return after;
  }

  std::optional<Target> reference(View label, std::size_t after) {
    if (context.references.empty()) {
      return {};
    }

    if (after < input.size() && input[after] == '[') {
      const auto begin = after + 1;
      auto pos = begin;

      while (pos < input.size() && input[pos] != ']' && pos - begin <= MAX_LABEL_BYTES) {
        work.charge();
        if (input[pos] == '[') {
          break;
        }
        pos += escaped(input, pos) ? 2 : 1;
      }

      if (pos < input.size() && input[pos] == ']') {
        if (pos != begin) {
          label = input.substr(begin, pos - begin);
        }
        after = pos + 1;
      }
    }

    if (label.size() > MAX_LABEL_BYTES) {
      return {};
    }
    work.charge(label.size());

    if (!validLabel(label)) {
      return {};
    }

    const auto found = context.references.find(normalizeReferenceLabel(label));

    if (found == context.references.end()) {
      return {};
    }

    return Target{found->second.destination, after};
  }

  std::size_t closeBracket(std::size_t close) {
    const auto bracket = brackets.back();
    brackets.pop_back();

    if (!bracket.image && bracket.start < lastLinkEnd) {
      return close + 1;
    }

    const auto begin = bracket.start + (bracket.image ? 2 : 1);
    std::optional<Target> target;

    if (close + 1 < input.size() && input[close + 1] == '(') {
      target = Destination(input, close + 2, work).parse();
    }

    if (!target) {
      target = reference(input.substr(begin, close - begin), close + 1);
    }

    if (!target) {
      return close + 1;
    }

    matchEmphasis(bracket.delimiterBase);
    const auto kind = bracket.image ? SpanKind::IMAGE : SpanKind::LINK;
    events.push_back({bracket.start, begin, Action::OPEN, kind, {target->destination}});
    events.push_back({close, target->end, Action::CLOSE, kind});
    if (!bracket.image) {
      lastLinkEnd = target->end;
    }

    return target->end;
  }

  std::size_t delimiter(std::size_t at) {
    const auto end = runEnd(at);
    const auto before = at ? neighbor(input, at - 1) : Neighbor::SPACE;
    const auto after = neighbor(input, end);
    const bool left = flanking(before, after);
    const bool right = flanking(after, before);
    const bool opens = left && (input[at] == '*' || !right || before == Neighbor::PUNCTUATION);
    const bool closes = right && (input[at] == '*' || !left || after == Neighbor::PUNCTUATION);

    if (opens || closes) {
      delimiters.push_back({at, end - at, input[at], opens, closes});
    }

    return end;
  }

  // CommonMark's rule of three uses the original run lengths, even after a partial match.
  static bool compatible(const Delimiter &left, const Delimiter &right) {
    return left.ch == right.ch && (!(left.closes || right.opens) || (left.length + right.length) % 3 != 0 ||
                                   (left.length % 3 == 0 && right.length % 3 == 0));
  }

  void matchEmphasis(std::size_t base) {
    openers.clear();
    // A failed search also rules out older candidates for the same marker,
    // opening permission and length modulo three. Store stable delimiter indices.
    std::array<std::size_t, 12> lowerBounds{};

    for (auto i = base; i < delimiters.size(); ++i) {
      auto &right = delimiters[i];
      auto remaining = right.length;

      while (right.closes && remaining && !openers.empty()) {
        auto &lower = lowerBounds[(right.ch == '*' ? 0 : 6) + (right.opens ? 3 : 0) + right.length % 3];
        auto candidate = openers.size();

        while (candidate && openers[candidate - 1] >= lower && !compatible(delimiters[openers[candidate - 1]], right)) {
          work.charge();
          --candidate;
        }

        if (!candidate || openers[candidate - 1] < lower) {
          lower = i;
          break;
        }

        work.charge();
        openers.resize(candidate);
        auto &left = delimiters[openers.back()];
        const auto width = left.available >= 2 && remaining >= 2 ? 2u : 1u;
        const auto kind = width == 2 ? SpanKind::STRONG : SpanKind::EMPHASIS;
        const auto begin = left.start + left.available - width;
        const auto end = right.start + right.length - remaining;
        events.push_back({begin, begin + width, Action::OPEN, kind});
        events.push_back({end, end + width, Action::CLOSE, kind});
        left.available -= width;
        remaining -= width;

        if (!left.available) {
          openers.pop_back();
        }
      }

      if (right.opens && remaining) {
        right.start += right.length - remaining;
        right.available = remaining;
        openers.push_back(i);
      }
    }

    delimiters.resize(base);
  }

  void prose(View text) {
    std::size_t start{};
    auto flush = [&](std::size_t end) {
      if (end > start) {
        sink.textPart(TextKind::NORMAL, text.substr(start, end - start));
      }
    };

    for (std::size_t pos = 0; pos < text.size();) {
      if (escaped(text, pos)) {
        flush(pos);
        pos += 2;
        start = pos - 1;
      } else if (text[pos] == '\0') {
        flush(pos);
        sink.textPart(TextKind::NULL_CHARACTER, text.substr(pos, 1));
        start = ++pos;
      } else if (text[pos] == '&') {
        const auto size = entityLength(text.substr(pos));

        if (!size) {
          ++pos;
          continue;
        }

        flush(pos);
        sink.textPart(TextKind::ENTITY, text.substr(pos, size));
        pos += size;
        start = pos;
      } else if (text[pos] == '\n' || (text[pos] == '\\' && pos + 1 < text.size() && text[pos + 1] == '\n')) {
        auto end = pos;
        const bool backslash = text[pos] == '\\';
        if (!backslash) {
          while (end > start && text[end - 1] == ' ') {
            --end;
          }
        }
        flush(end);
        const auto kind = backslash || pos - end >= 2 ? TextKind::HARD_BREAK : TextKind::SOFT_BREAK;
        sink.textPart(kind, {});
        pos += backslash ? 2 : 1;
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) {
          ++pos;
        }
        start = pos;
      } else {
        ++pos;
      }
    }

    flush(text.size());
  }

  void emitCode(View body) {
    while (!body.empty()) {
      const auto end = body.find_first_of(View("\n\0", 2));
      if (end) {
        sink.textPart(TextKind::CODE, body.substr(0, end));
      }

      if (end == View::npos) {
        break;
      }

      if (body[end] == '\n') {
        sink.textPart(TextKind::CODE, " ");
      } else {
        sink.textPart(TextKind::NULL_CHARACTER, body.substr(end, 1));
      }
      body.remove_prefix(end + 1);
    }
  }

  void emit(const Event &event) {
    if (event.action == Action::CLOSE) {
      sink.leaveSpan(event.kind);
      --depth;

      return;
    }

    if (depth >= context.maxNesting) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown inline nesting exceeds the configured limit");
    }

    auto info = event.info;
    info.literalDestination = event.action == Action::URI || event.action == Action::EMAIL;
    std::string mail;
    if (event.action == Action::EMAIL) {
      mail = "mailto:";
      mail.append(info.destination);
      info.destination = mail;
    }

    sink.enterSpan(event.kind, info);
    if (event.action == Action::OPEN) {
      ++depth;

      return;
    }

    if (event.action == Action::CODE) {
      emitCode(info.destination);
    } else if (event.action == Action::URI || event.action == Action::EMAIL) {
      sink.textPart(TextKind::NORMAL, event.info.destination);
    }

    sink.leaveSpan(event.kind);
  }
};
} // namespace

std::string normalizeReferenceLabel(std::string_view label) {
  std::string result;
  bool pendingSpace{};

  for (std::size_t pos = 0; pos < label.size();) {
    if (space(label[pos])) {
      pendingSpace = !result.empty();
      ++pos;
      continue;
    }

    if (pendingSpace) {
      result.push_back(' ');
      pendingSpace = false;
    }

    const auto start = pos;
    const auto ch = scalar(label, pos);
    const auto &folds = unicode::CASE_FOLD;
    const auto fold = std::ranges::lower_bound(folds, ch, {}, &unicode::Fold::from);

    result.append(fold != std::end(folds) && fold->from == ch ? fold->replacement : label.substr(start, pos - start));
  }

  return result;
}

void parseInline(std::string_view input, Sink &sink, const InlineContext &context, unsigned nesting) {
  InlineParser(input, sink, context, nesting).run();
}
} // namespace reader::formats::markdown
