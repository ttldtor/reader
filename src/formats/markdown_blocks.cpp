// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markdown_events.hpp"
#include "markdown_scratch.hpp"
#include "markdown_ticks.hpp"
#include "parse_budget.hpp"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace reader::formats::markdown {
namespace {
constexpr unsigned MAX_BLOCK_DEPTH = 256;
constexpr std::size_t WORK_PER_INPUT_BYTE = 64;
constexpr std::size_t MINIMUM_WORK_UNITS = 1024;
constexpr char BACKTICK = 0x60;
constexpr unsigned TAB_COLUMNS = 4;

struct Line {
  std::string_view text;
  std::size_t offset{};
};

bool horizontalSpace(char ch) {
  return ch == ' ' || ch == '\t';
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && horizontalSpace(text.front())) {
    text.remove_prefix(1);
  }

  while (!text.empty() && horizontalSpace(text.back())) {
    text.remove_suffix(1);
  }

  return text;
}

unsigned indentation(std::string_view text) {
  unsigned columns{};

  for (const auto ch : text) {
    if (ch == ' ') {
      ++columns;
    } else if (ch == '\t') {
      columns += TAB_COLUMNS - columns % TAB_COLUMNS;
    } else {
      break;
    }
  }

  return columns;
}

Line stripColumns(Line line, unsigned count) {
  unsigned columns{};
  std::size_t bytes{};

  while (bytes < line.text.size() && columns < count && horizontalSpace(line.text[bytes])) {
    columns += line.text[bytes] == '\t' ? TAB_COLUMNS - columns % TAB_COLUMNS : 1;
    ++bytes;
  }

  return {line.text.substr(bytes), line.offset + bytes};
}

bool blank(const Line &line) {
  return trim(line.text).empty();
}

std::size_t workLimit(std::size_t size, std::size_t unitsPerByte = WORK_PER_INPUT_BYTE) {
  constexpr auto MAXIMUM = std::numeric_limits<std::size_t>::max();

  return size > (MAXIMUM - MINIMUM_WORK_UNITS) / unitsPerByte ? MAXIMUM : size * unitsPerByte + MINIMUM_WORK_UNITS;
}

struct Marker {
  bool valid{};
  bool ordered{};
  char delimiter{};
  unsigned indent{};
  unsigned contentIndent{};
  std::size_t contentBytes{};
  std::uint64_t number{1};
};

Marker listMarker(std::string_view source) {
  Marker marker;
  std::size_t index{};

  while (index < source.size() && source[index] == ' ' && index < 4) {
    ++index;
  }

  if (index >= source.size() || index > 3) {
    return marker;
  }

  marker.indent = static_cast<unsigned>(index);
  const auto start = index;

  if (source[index] == '-' || source[index] == '+' || source[index] == '*') {
    marker.delimiter = source[index++];
  } else {
    marker.ordered = true;
    marker.number = 0;

    while (index < source.size() && source[index] >= '0' && source[index] <= '9' && index - start < 9) {
      marker.number = marker.number * 10 + static_cast<unsigned>(source[index++] - '0');
    }

    if (index == start || index >= source.size() || (source[index] != '.' && source[index] != ')')) {
      return {};
    }

    marker.delimiter = source[index++];
  }

  if (index < source.size() && !horizontalSpace(source[index])) {
    return {};
  }

  unsigned columns = static_cast<unsigned>(index);

  if (index == source.size()) {
    marker.contentBytes = index;
    marker.contentIndent = columns + 1;
  } else {
    const auto whitespaceStart = index;
    const auto markerEnd = columns;

    while (index < source.size() && horizontalSpace(source[index])) {
      columns += source[index++] == '\t' ? TAB_COLUMNS - columns % TAB_COLUMNS : 1;
    }

    if (columns - markerEnd > 4) {
      index = whitespaceStart + 1;
      columns = markerEnd + 1;
    }

    marker.contentBytes = index;
    marker.contentIndent = columns;
  }

  marker.valid = true;

  return marker;
}

bool sameList(const Marker &left, const Marker &right) {
  return right.valid && left.indent == right.indent && left.ordered == right.ordered &&
         left.delimiter == right.delimiter;
}

bool quoteLine(Line line, Line &content) {
  const auto indent = indentation(line.text);

  if (indent > 3) {
    return false;
  }

  content = stripColumns(line, indent);

  if (content.text.empty() || content.text.front() != '>') {
    return false;
  }

  content.text.remove_prefix(1);
  ++content.offset;

  if (!content.text.empty() && horizontalSpace(content.text.front())) {
    content.text.remove_prefix(1);
    ++content.offset;
  }

  return true;
}

struct Fence {
  char delimiter{};
  std::size_t width{};
  unsigned indent{};
  std::string_view language;
};

Fence openingFence(std::string_view line) {
  const auto indent = indentation(line);

  if (indent > 3) {
    return {};
  }

  line.remove_prefix(std::min<std::size_t>(indent, line.size()));

  if (line.empty() || (line.front() != BACKTICK && line.front() != '~')) {
    return {};
  }

  Fence fence{line.front(), 0, indent, {}};

  while (fence.width < line.size() && line[fence.width] == fence.delimiter) {
    ++fence.width;
  }

  if (fence.width < 3) {
    return {};
  }

  auto info = trim(line.substr(fence.width));

  if (fence.delimiter == BACKTICK && info.find(BACKTICK) != std::string_view::npos) {
    return {};
  }

  fence.language = info.substr(0, info.find_first_of(" \t"));

  return fence;
}

bool closingFence(std::string_view line, const Fence &fence) {
  const auto indent = indentation(line);

  if (indent > 3) {
    return false;
  }

  line = line.substr(std::min<std::size_t>(indent, line.size()));
  std::size_t count{};

  while (count < line.size() && line[count] == fence.delimiter) {
    ++count;
  }

  return count >= fence.width && trim(line.substr(count)).empty();
}

unsigned atxHeading(std::string_view line, std::string_view &content) {
  const auto indent = indentation(line);

  if (indent > 3) {
    return 0;
  }

  line = line.substr(std::min<std::size_t>(indent, line.size()));
  unsigned level{};

  while (level < line.size() && line[level] == '#') {
    ++level;
  }

  if (level == 0 || level > 6 || (level < line.size() && !horizontalSpace(line[level]))) {
    return 0;
  }

  content = trim(line.substr(level));
  auto end = content.size();

  while (end > 0 && content[end - 1] == '#') {
    --end;
  }

  if (end < content.size() && (end == 0 || horizontalSpace(content[end - 1]))) {
    content = trim(content.substr(0, end));
  }

  return level;
}

unsigned setextHeading(std::string_view line) {
  if (indentation(line) > 3) {
    return 0;
  }

  line = trim(line);

  if (line.empty() || (line.front() != '=' && line.front() != '-')) {
    return 0;
  }

  return std::all_of(line.begin(), line.end(),
                     [&](char ch) {
                       return ch == line.front();
                     })
           ? (line.front() == '=' ? 1 : 2)
           : 0;
}

bool thematicBreak(std::string_view line) {
  if (indentation(line) > 3) {
    return false;
  }

  line = trim(line);

  if (line.empty() || (line.front() != '*' && line.front() != '-' && line.front() != '_')) {
    return false;
  }

  unsigned count{};

  for (const auto ch : line) {
    if (ch == line.front()) {
      ++count;
    } else if (!horizontalSpace(ch)) {
      return false;
    }
  }

  return count >= 3;
}

struct Note {
  std::vector<Line> lines;
  unsigned id{};
  unsigned references{};
};

struct Item {
  std::vector<Line> lines;
  bool separated{};
};

class Parser {
public:
  Parser(std::string_view input, Sink &sink, const Limits &limits)
      : sink(sink), limits(limits), work(workLimit(input.size()), "Markdown inline parsing exceeds its work budget"),
        blockWork(workLimit(input.size(), MAX_BLOCK_DEPTH * 8), "Markdown container parsing exceeds its work budget"),
        scratch(std::max<std::size_t>(limits.maxExpandedBytes, 1024 * 1024),
                "Markdown temporary data exceeds its allocation budget"),
        context{references,
                [this](std::string_view label) {
                  return useNote(label);
                },
                work, MAX_BLOCK_DEPTH, std::max<std::size_t>(limits.maxExpandedBytes, 1024 * 1024)} {
  }

  void run(std::string_view input) {
    std::vector<Line> lines;
    std::size_t start{};

    while (start < input.size()) {
      const auto end = input.find('\n', start);
      const auto length = end == std::string_view::npos ? input.size() - start : end - start;

      appendScratch(lines, Line{input.substr(start, length), start});
      start += length + (end == std::string_view::npos ? 0 : 1);
    }

    sink.enterBlock(BlockKind::DOCUMENT);
    region(std::move(lines), 0);

    // References inside a note may discover later notes. The vector owns labels,
    // so appending a newly used note cannot invalidate the current map entry.
    for (std::size_t index = 0; index < usedNotes.size(); ++index) {
      const auto label = usedNotes[index];
      auto &note = notes.at(label);
      const BlockInfo detail{.noteId = note.id, .referenceCount = note.references};

      sink.enterBlock(BlockKind::FOOTNOTE, detail);
      scratch.chargeProduct(note.lines.size(), sizeof(Line));
      region(note.lines, 0);
      sink.leaveBlock(BlockKind::FOOTNOTE);
    }

    sink.leaveBlock(BlockKind::DOCUMENT);
  }

private:
  Sink &sink;
  const Limits &limits;
  ParseBudget work;
  ParseBudget blockWork;
  ParseBudget scratch;
  LinkReferences references;
  std::unordered_map<std::string, Note> notes;
  std::vector<std::string> usedNotes;
  InlineContext context;
  Scratch tableScratch{context.maxScratchBytes};

  template <class Value> void appendScratch(std::vector<Value> &destination, Value value) {
    if (destination.size() == destination.capacity()) {
      const auto capacity = destination.capacity();
      const auto next = capacity == 0 ? 1
                        : capacity > std::numeric_limits<std::size_t>::max() / 2
                          ? std::numeric_limits<std::size_t>::max()
                          : capacity * 2;

      scratch.chargeProduct(next, sizeof(Value));
      destination.reserve(next);
    }

    destination.push_back(std::move(value));
  }

  void appendScratch(std::string &destination, std::string_view value) {
    scratch.chargeProduct(value.size(), 2);
    destination.append(value);
  }

  void checkDepth(unsigned depth) const {
    if (depth >= MAX_BLOCK_DEPTH) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown nesting exceeds the supported limit");
    }
  }

  std::optional<FootnoteReference> useNote(std::string_view label) {
    auto found = notes.find(normalizeReferenceLabel(label));

    if (found == notes.end()) {
      return std::nullopt;
    }

    auto &note = found->second;

    if (note.id == 0) {
      if (usedNotes.size() >= limits.maxBlocks || usedNotes.size() >= std::numeric_limits<unsigned>::max()) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown footnotes exceed the configured block limit");
      }

      note.id = static_cast<unsigned>(usedNotes.size() + 1);
      scratch.charge(found->first.size());
      appendScratch(usedNotes, found->first);
    }

    if (note.references == std::numeric_limits<unsigned>::max()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown footnote references exceed the supported limit");
    }

    return FootnoteReference{note.id, ++note.references};
  }

  struct ParsedReference {
    std::string label;
    std::string destination;
    std::size_t lastLine{};
  };

  std::optional<ParsedReference> readReference(const std::vector<Line> &lines, std::size_t index) {
    constexpr std::size_t MAX_REFERENCE_LABEL_BYTES = 4 * 999;
    auto value = trim(lines[index].text);
    std::string joined;
    std::size_t last = index;

    auto extend = [&]() {
      if (last + 1 >= lines.size() || blank(lines[last + 1])) {
        return false;
      }

      if (joined.empty()) {
        appendScratch(joined, value);
      }

      appendScratch(joined, "\n");
      appendScratch(joined, trim(lines[++last].text));
      value = joined;

      return true;
    };

    std::size_t closing{1};

    while (true) {
      while (closing < value.size() && closing <= MAX_REFERENCE_LABEL_BYTES + 1) {
        if (value[closing] == '\\' && closing + 1 < value.size()) {
          closing += 2;
        } else if (value[closing] == '[') {
          return std::nullopt;
        } else if (value[closing] == ']') {
          break;
        } else {
          ++closing;
        }
      }

      if (closing > MAX_REFERENCE_LABEL_BYTES + 1) {
        return std::nullopt;
      }

      if (closing < value.size()) {
        break;
      }

      if (!extend()) {
        return std::nullopt;
      }
    }

    if (closing + 1 >= value.size() || value[closing + 1] != ':') {
      return std::nullopt;
    }

    auto label = normalizeReferenceLabel(value.substr(1, closing - 1));

    if (label.empty()) {
      return std::nullopt;
    }

    auto position = closing + 2;

    while (position < value.size() && (horizontalSpace(value[position]) || value[position] == '\n')) {
      ++position;
    }

    if (position == value.size()) {
      if (!extend()) {
        return std::nullopt;
      }

      while (position < value.size() && (horizontalSpace(value[position]) || value[position] == '\n')) {
        ++position;
      }
    }

    if (position == value.size()) {
      return std::nullopt;
    }

    const auto start = position;
    std::string_view target;

    if (value[position] == '<') {
      ++position;
      const auto begin = position;

      while (position < value.size() && value[position] != '>') {
        if (value[position] == '<' || value[position] == '\n' || value[position] == '\0') {
          return std::nullopt;
        }

        if (value[position] == '\\' && position + 1 < value.size()) {
          ++position;
        }

        ++position;
      }

      if (position == value.size()) {
        return std::nullopt;
      }

      target = value.substr(begin, position - begin);
      ++position;
    } else {
      unsigned parentheses{};

      while (position < value.size() && !horizontalSpace(value[position]) && value[position] != '\n') {
        const auto ch = value[position++];

        if (ch == '\\' && position < value.size()) {
          ++position;
        } else if (ch == '(') {
          if (++parentheses > MAX_BLOCK_DEPTH) {
            return std::nullopt;
          }
        } else if (ch == ')') {
          if (parentheses == 0) {
            return std::nullopt;
          }

          --parentheses;
        } else if (ch == '<' || static_cast<unsigned char>(ch) < 0x20) {
          return std::nullopt;
        }
      }

      if (parentheses != 0 || position == start) {
        return std::nullopt;
      }

      target = value.substr(start, position - start);
    }

    ParsedReference result{std::move(label), std::string(target), last};
    bool separated{};

    while (position < value.size() && (horizontalSpace(value[position]) || value[position] == '\n')) {
      separated = true;
      ++position;
    }

    // A title on a following line is optional. If it is invalid, the destination
    // remains a definition and that following line remains ordinary source.
    const auto beforeTitle = last;
    const auto beforePosition = position;
    bool optionalTitle{};

    if (position == value.size() && last + 1 < lines.size()) {
      const auto next = trim(lines[last + 1].text);

      if (!next.empty() && (next.front() == '"' || next.front() == '\'' || next.front() == '(')) {
        optionalTitle = true;
        separated = true;
        extend();

        while (position < value.size() && (horizontalSpace(value[position]) || value[position] == '\n')) {
          ++position;
        }
      }
    }

    if (position < value.size()) {
      const auto opener = value[position];

      if (!separated || (opener != '"' && opener != '\'' && opener != '(')) {
        return std::nullopt;
      }

      const auto closer = opener == '(' ? ')' : opener;

      ++position;

      while (true) {
        while (position < value.size() && value[position] != closer) {
          if (value[position] == '\\' && position + 1 < value.size()) {
            ++position;
          } else if (opener == '(' && value[position] == '(') {
            return std::nullopt;
          }

          ++position;
        }

        if (position < value.size()) {
          ++position;

          break;
        }

        if (!extend()) {
          return optionalTitle ? std::optional<ParsedReference>(
                                   ParsedReference{std::move(result.label), std::move(result.destination), beforeTitle})
                               : std::nullopt;
        }
      }

      if (!trim(value.substr(position)).empty()) {
        return optionalTitle ? std::optional<ParsedReference>(
                                 ParsedReference{std::move(result.label), std::move(result.destination), beforeTitle})
                             : std::nullopt;
      }

      result.lastLine = last;
    }

    (void)beforePosition;

    return result;
  }

  // Definitions are collected before the current container is rendered, allowing
  // forward references without retaining any borrowed slice in the final model.
  std::vector<Line> definitions(const std::vector<Line> &lines) {
    std::vector<Line> body;
    Fence literalFence;
    bool canDefine = true;

    for (std::size_t index = 0; index < lines.size(); ++index) {
      const auto line = lines[index];

      blockWork.charge(line.text.size() + 1);

      if (literalFence.width != 0) {
        appendScratch(body, line);

        if (closingFence(line.text, literalFence)) {
          literalFence = {};
        }

        canDefine = true;

        continue;
      }

      literalFence = openingFence(line.text);

      if (literalFence.width != 0) {
        appendScratch(body, line);
        canDefine = true;

        continue;
      }

      const auto indent = indentation(line.text);
      auto value = trim(line.text);

      if (blank(line)) {
        appendScratch(body, line);
        canDefine = true;

        continue;
      }

      if (indent > 3 || !value.starts_with('[') || !canDefine) {
        appendScratch(body, line);
        canDefine = startsBlock(line);

        continue;
      }

      const bool footnote = value.starts_with("[^");
      const auto closing = value.find("]:");

      if (footnote && closing != std::string_view::npos && closing > 2) {
        const auto label = normalizeReferenceLabel(value.substr(2, closing - 2));
        const auto destination = trim(value.substr(closing + 2));

        if (label.empty()) {
          appendScratch(body, line);
          canDefine = false;

          continue;
        }

        Note note;
        const auto firstOffset = line.offset + static_cast<std::size_t>(destination.data() - line.text.data());

        appendScratch(note.lines, Line{destination, firstOffset});

        while (index + 1 < lines.size()) {
          const auto &next = lines[index + 1];

          if (indentation(next.text) >= 4) {
            appendScratch(note.lines, stripColumns(next, 4));
            ++index;
          } else if (blank(next) && index + 2 < lines.size() && indentation(lines[index + 2].text) >= 4) {
            appendScratch(note.lines, next);
            ++index;
          } else {
            break;
          }
        }

        if (notes.size() >= limits.maxBlocks && !notes.contains(label)) {
          throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown definitions exceed the configured block limit");
        }

        scratch.charge(label.size() + sizeof(Note));
        notes.try_emplace(label, std::move(note));

        continue;
      }

      auto definition = !footnote ? readReference(lines, index) : std::nullopt;

      if (!definition) {
        appendScratch(body, line);
        canDefine = false;

        continue;
      }

      if (references.size() >= limits.maxBlocks && !references.contains(definition->label)) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown definitions exceed the configured block limit");
      }

      scratch.charge(definition->label.size() + definition->destination.size() + sizeof(LinkReference));
      references.try_emplace(std::move(definition->label), LinkReference{std::move(definition->destination)});
      index = definition->lastLine;
    }

    return body;
  }

  bool startsBlock(Line line, bool interruptParagraph = false) {
    blockWork.charge(line.text.size() + 1);
    Line quoted;
    std::string_view heading;
    const auto marker = listMarker(line.text);

    return quoteLine(line, quoted) || openingFence(line.text).width != 0 || atxHeading(line.text, heading) != 0 ||
           thematicBreak(line.text) ||
           (marker.valid && (!interruptParagraph || !marker.ordered || marker.number == 1) &&
            (!interruptParagraph || marker.contentBytes < line.text.size()));
  }

  void inlineBlock(BlockKind kind, std::string_view value, std::size_t offset, unsigned depth,
                   const BlockInfo &detail = {}) {
    sink.enterBlock(kind, detail);
    sink.sourceOffset(offset);
    parseInline(value, sink, context, depth);
    sink.leaveBlock(kind);
  }

  void code(const std::vector<Line> &lines, std::size_t &index, const Fence &fence) {
    const bool fenced = fence.width != 0;
    const auto first = index;
    std::string value;

    if (fenced) {
      ++index;
    }

    std::size_t trailingBlank{};

    while (index < lines.size()) {
      blockWork.charge(lines[index].text.size() + 1);

      if (fenced && closingFence(lines[index].text, fence)) {
        ++index;

        break;
      }

      if (!fenced && !blank(lines[index]) && indentation(lines[index].text) < 4) {
        break;
      }

      const auto indentationToRemove = fenced ? fence.indent : 4;
      auto content = lines[index].text;
      unsigned consumedColumns{};
      std::size_t consumedBytes{};

      while (consumedBytes < content.size() && consumedColumns < indentationToRemove &&
             horizontalSpace(content[consumedBytes])) {
        consumedColumns += content[consumedBytes++] == '\t' ? TAB_COLUMNS - consumedColumns % TAB_COLUMNS : 1;
      }

      content.remove_prefix(consumedBytes);
      unsigned column = consumedColumns > indentationToRemove ? consumedColumns - indentationToRemove : 0;

      scratch.chargeProduct(column, 2);
      value.append(column, ' ');

      for (const auto ch : content) {
        if (ch == '\t') {
          const auto spaces = TAB_COLUMNS - column % TAB_COLUMNS;

          scratch.chargeProduct(spaces, 2);
          value.append(spaces, ' ');
          column += spaces;
        } else {
          scratch.charge(2);
          value += ch;
          ++column;
        }
      }

      scratch.charge(2);
      value += '\n';

      if (!fenced && blank(lines[index])) {
        trailingBlank += content.size() + 1;
      } else {
        trailingBlank = 0;
      }

      ++index;
    }

    if (!fenced && trailingBlank != 0) {
      value.resize(value.size() - trailingBlank);
    }

    sink.enterBlock(BlockKind::CODE, {.language = fence.language});
    sink.sourceOffset(lines[fenced && first + 1 < lines.size() ? first + 1 : first].offset);
    sink.textPart(TextKind::CODE, value);
    sink.leaveBlock(BlockKind::CODE);
  }

  std::pmr::vector<std::string_view> cells(std::string_view line) {
    line = trim(line);

    if (!line.empty() && line.front() == '|') {
      line.remove_prefix(1);
    }

    CodeSpans ticks(line, &tableScratch);
    bool label{};
    std::pmr::vector<std::string_view> result{&tableScratch};
    std::size_t start{};

    for (std::size_t index = 0; index < line.size(); ++index) {
      if (line[index] == '\\' && index + 1 < line.size()) {
        ++index;
      } else if (line[index] == BACKTICK) {
        index = ticks.scan(index).end - 1;
      } else if (line[index] == '[') {
        label = true;
      } else if (label && line[index] == ']' && line.substr(index).starts_with("](")) {
        if (auto end = linkTargetEnd(line, index + 2, work)) {
          index = *end - 1;
        }
        label = false;
      } else if (line[index] == '|') {
        label = false;
        if (result.size() >= limits.maxBlocks) {
          throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown table exceeds the configured cell limit");
        }

        result.push_back(trim(line.substr(start, index - start)));
        start = index + 1;
      }
    }

    if (start == line.size() && start != 0) {
      return result;
    }

    if (result.size() >= limits.maxBlocks) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markdown table exceeds the configured cell limit");
    }

    result.push_back(trim(line.substr(start)));

    return result;
  }

  std::pmr::vector<Alignment> tableAlignment(std::string_view line) {
    if (line.find('|') == std::string_view::npos || indentation(line) > 3 ||
        line.find_first_not_of("-:| \t") != std::string_view::npos) {
      return {};
    }

    std::pmr::vector<Alignment> result{&tableScratch};

    for (auto part : cells(line)) {
      const bool left = part.starts_with(':');
      const bool right = part.ends_with(':');

      if (left) {
        part.remove_prefix(1);
      }

      if (right && !part.empty()) {
        part.remove_suffix(1);
      }

      if (part.empty() || !std::all_of(part.begin(), part.end(), [](char ch) {
            return ch == '-';
          })) {
        return {};
      }

      result.push_back(left && right ? Alignment::CENTER : right ? Alignment::RIGHT : Alignment::LEFT);
    }

    return result;
  }

  void tableRow(Line line, const std::pmr::vector<Alignment> &alignment, bool header, unsigned depth) {
    auto values = cells(line.text);

    sink.enterBlock(BlockKind::ROW);
    sink.sourceOffset(line.offset);

    for (std::size_t index = 0; index < alignment.size(); ++index) {
      const auto kind = header ? BlockKind::HEADER_CELL : BlockKind::CELL;

      sink.enterBlock(kind, {.alignment = alignment[index]});

      if (index < values.size()) {
        parseInline(values[index], sink, context, depth);
      }

      sink.leaveBlock(kind);
    }

    sink.leaveBlock(BlockKind::ROW);
  }

  bool itemLoose(const std::vector<Line> &lines) {
    bool nestedList{};
    bool hadDirect{};

    for (std::size_t index = 0; index < lines.size(); ++index) {
      if (blank(lines[index])) {
        if (!nestedList && hadDirect && index + 1 < lines.size()) {
          return true;
        }

        if (nestedList && index + 1 < lines.size() && !blank(lines[index + 1]) &&
            indentation(lines[index + 1].text) == 0 && !listMarker(lines[index + 1].text).valid) {
          return true;
        }
      } else if (listMarker(lines[index].text).valid) {
        nestedList = true;
      } else if (indentation(lines[index].text) == 0) {
        hadDirect = true;
        nestedList = false;
      }
    }

    return false;
  }

  void list(const std::vector<Line> &lines, std::size_t &index, const Marker &first, unsigned depth) {
    std::vector<Item> items;
    bool loose{};

    while (index < lines.size()) {
      auto marker = listMarker(lines[index].text);

      if (!sameList(first, marker)) {
        break;
      }

      Item item;
      const auto &initial = lines[index++];

      appendScratch(item.lines, Line{initial.text.substr(marker.contentBytes), initial.offset + marker.contentBytes});
      bool separated{};
      bool previousBlank{};

      while (index < lines.size()) {
        const auto &next = lines[index];
        const auto nextMarker = listMarker(next.text);

        if (sameList(first, nextMarker)) {
          separated = previousBlank;

          break;
        }

        if (blank(next)) {
          appendScratch(item.lines, next);
          previousBlank = true;
          ++index;

          continue;
        }

        if (indentation(next.text) >= marker.contentIndent) {
          appendScratch(item.lines, stripColumns(next, marker.contentIndent));
          previousBlank = false;
          ++index;

          continue;
        }

        if (!previousBlank && !startsBlock(next, true)) {
          appendScratch(item.lines, next);
          ++index;

          continue;
        }

        break;
      }

      while (!item.lines.empty() && blank(item.lines.back())) {
        item.lines.pop_back();
      }

      item.separated = separated;
      loose = loose || separated || itemLoose(item.lines);
      appendScratch(items, std::move(item));
    }

    const auto kind = first.ordered ? BlockKind::ORDERED_LIST : BlockKind::UNORDERED_LIST;

    sink.enterBlock(kind, {.start = first.number, .tight = !loose});

    for (auto &item : items) {
      BlockInfo detail;

      if (!item.lines.empty()) {
        auto &text = item.lines.front().text;

        if (text.size() >= 3 && text[0] == '[' && text[2] == ']' &&
            (text[1] == ' ' || text[1] == 'x' || text[1] == 'X') && (text.size() == 3 || horizontalSpace(text[3]))) {
          detail.task = true;
          detail.taskMark = text[1];

          const auto remove = std::min<std::size_t>(4, text.size());

          item.lines.front().offset += remove;
          text.remove_prefix(remove);
        }
      }

      sink.enterBlock(BlockKind::ITEM, detail);
      region(std::move(item.lines), depth + 1);
      sink.leaveBlock(BlockKind::ITEM);
    }

    sink.leaveBlock(kind);
  }

  void region(std::vector<Line> source, unsigned depth) {
    checkDepth(depth);
    const auto lines = definitions(source);
    std::size_t index{};

    while (index < lines.size()) {
      blockWork.charge(lines[index].text.size() + 1);

      if (blank(lines[index])) {
        ++index;

        continue;
      }

      const auto fence = openingFence(lines[index].text);

      if (fence.width != 0 || indentation(lines[index].text) >= 4) {
        code(lines, index, fence);

        continue;
      }

      Line content;

      if (quoteLine(lines[index], content)) {
        std::vector<Line> quoted;
        bool previousBlank{};

        while (index < lines.size()) {
          if (quoteLine(lines[index], content)) {
            appendScratch(quoted, content);
            previousBlank = blank(content);
            ++index;
          } else if (!previousBlank && !blank(lines[index]) && !startsBlock(lines[index], true)) {
            appendScratch(quoted, lines[index++]);
          } else {
            break;
          }
        }

        sink.enterBlock(BlockKind::QUOTE);
        region(std::move(quoted), depth + 1);
        sink.leaveBlock(BlockKind::QUOTE);

        continue;
      }

      std::string_view heading;
      const auto level = atxHeading(lines[index].text, heading);

      if (level != 0) {
        inlineBlock(BlockKind::HEADING, heading,
                    lines[index].offset + static_cast<std::size_t>(heading.data() - lines[index].text.data()), depth,
                    {.level = level});
        ++index;

        continue;
      }

      if (thematicBreak(lines[index].text)) {
        sink.enterBlock(BlockKind::THEMATIC_BREAK);
        sink.leaveBlock(BlockKind::THEMATIC_BREAK);
        ++index;

        continue;
      }

      const auto marker = listMarker(lines[index].text);

      if (marker.valid) {
        list(lines, index, marker, depth);

        continue;
      }

      auto alignment = index + 1 < lines.size() ? tableAlignment(lines[index + 1].text) : std::pmr::vector<Alignment>{};

      if (!alignment.empty()) {
        sink.enterBlock(BlockKind::TABLE);
        tableRow(lines[index], alignment, true, depth);
        index += 2;

        while (index < lines.size() && !blank(lines[index]) && !startsBlock(lines[index], true)) {
          tableRow(lines[index++], alignment, false, depth);
        }

        sink.leaveBlock(BlockKind::TABLE);

        continue;
      }

      const auto first = index;
      std::string paragraph;
      unsigned setext{};

      while (index < lines.size() && !blank(lines[index])) {
        if (index > first) {
          setext = setextHeading(lines[index].text);

          if (setext != 0) {
            ++index;

            break;
          }

          if (startsBlock(lines[index], true)) {
            break;
          }

          if (index + 1 < lines.size() && !tableAlignment(lines[index + 1].text).empty()) {
            break;
          }

          appendScratch(paragraph, "\n");
        }

        auto text = lines[index].text;
        const auto leading = indentation(text);

        if (leading < 4) {
          text = stripColumns(lines[index], leading).text;
        }

        appendScratch(paragraph, text);
        ++index;
      }

      inlineBlock(setext != 0 ? BlockKind::HEADING : BlockKind::PARAGRAPH, paragraph, lines[first].offset, depth,
                  {.level = setext});
    }
  }
};
} // namespace

void parseBlocks(std::string_view input, Sink &sink, const Limits &limits) {
  Parser parser(input, sink, limits);

  parser.run(input);
}
} // namespace reader::formats::markdown
