// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "code_regions.hpp"
#include "internal.hpp"
#include "markup_node.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace reader::formats {
namespace {
constexpr std::size_t MAX_RANGE_BYTES = 16 * 1024;
constexpr std::size_t MAX_RANGE_PARAGRAPHS = 96;
constexpr std::size_t MAX_RANGE_LINES = 256;
constexpr std::size_t MAX_DOCUMENT_PROBE_BYTES = 4 * 1024 * 1024;
constexpr std::size_t MAX_DOCUMENT_NODE_VISITS = 128 * 1024;
constexpr std::size_t MAX_INLINE_DEPTH = 128;
constexpr std::size_t MAX_SOURCE_DEPTH = 256;
constexpr std::size_t MAX_METADATA_CLASS_BYTES = 1024;

bool whitespace(char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f';
}

bool asciiLetter(char value) {
  return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

bool digit(char value) {
  return value >= '0' && value <= '9';
}

bool identifierByte(char value) {
  return asciiLetter(value) || digit(value) || value == '_' || static_cast<unsigned char>(value) >= 128;
}

bool asciiIdentifier(std::string_view value, bool constant = false) {
  if (value.empty() || !(asciiLetter(value.front()) || value.front() == '_') ||
      (constant && !(value.front() >= 'A' && value.front() <= 'Z'))) {
    return false;
  }

  return std::ranges::all_of(value, [](char ch) {
    return asciiLetter(ch) || digit(ch) || ch == '_';
  });
}

bool explicitLanguage(MarkupNode node) {
  if (!node.attribute("data-code-language").empty() || !node.attribute("data-language").empty() ||
      !node.attribute("language").empty()) {
    return true;
  }

  const auto classes = node.attribute("class");

  if (classes.size() > MAX_METADATA_CLASS_BYTES) {
    return true;
  }

  return classes.find("language-") != std::string_view::npos || classes.find("lang-") != std::string_view::npos;
}

bool semanticCode(std::string_view name) {
  return name == "pre" || name == "code" || name == "tt" || name == "samp" || name == "kbd";
}

bool inlineElement(std::string_view name) {
  constexpr std::array NAMES = {"span",   "i",   "b",   "em",    "strong", "u",   "s",
                                "strike", "sub", "sup", "small", "big",    "font"};

  return std::ranges::find(NAMES, name) != NAMES.end();
}

struct Budget {
  std::size_t bytes{MAX_DOCUMENT_PROBE_BYTES};
  std::size_t nodes{MAX_DOCUMENT_NODE_VISITS};

  bool visit() {
    if (!nodes) {
      return false;
    }

    --nodes;

    return true;
  }
};

bool appendProbe(std::string_view text, std::string &probe, Budget &budget) {
  if (text.size() > budget.bytes) {
    budget.bytes = 0;

    return false;
  }

  budget.bytes -= text.size();

  if (text.size() > MAX_RANGE_BYTES - probe.size()) {
    return false;
  }

  // Normalize only this owned probe, never the DOM or eventual displayed text.
  for (std::size_t index = 0; index < text.size(); ++index) {
    if (static_cast<unsigned char>(text[index]) == 0xc2 && index + 1 < text.size() &&
        static_cast<unsigned char>(text[index + 1]) == 0xa0) {
      probe += ' ';
      ++index;
    } else {
      probe += text[index];
    }
  }

  return true;
}

bool paragraphProbe(MarkupNode paragraph, std::string &probe, Budget &budget) {
  if (!paragraph.isSemanticElement() || paragraph.name() != "p" || explicitLanguage(paragraph)) {
    return false;
  }

  auto current = paragraph.firstChild();
  std::size_t depth{};

  while (current) {
    if (!budget.visit()) {
      return false;
    }

    if (current.isText()) {
      if (!appendProbe(current.text(), probe, budget)) {
        return false;
      }
    } else if (current.isElement()) {
      if (!current.isSemanticElement() || explicitLanguage(current)) {
        return false;
      }

      const auto name = current.name();

      if (name == "br") {
        if (!appendProbe("\n", probe, budget)) {
          return false;
        }
      } else if (!inlineElement(name)) {
        return false;
      }
    }

    if (current.firstChild()) {
      if (++depth > MAX_INLINE_DEPTH) {
        return false;
      }

      current = current.firstChild();

      continue;
    }

    while (current != paragraph && !current.nextSibling()) {
      current = current.parent();

      if (depth) {
        --depth;
      }
    }

    if (current == paragraph) {
      break;
    }

    current = current.nextSibling();
  }

  return true;
}

enum class TokenKind {
  WORD,
  NUMBER,
  STRING,
  SYMBOL
};

struct Token {
  std::string_view text;
  TokenKind kind;
};

bool tokenize(std::string_view line, std::vector<Token> &tokens) {
  std::vector<char> brackets;

  for (std::size_t index = 0; index < line.size();) {
    const char ch = line[index];

    if (whitespace(ch)) {
      ++index;

      continue;
    }

    if (ch == '#') {
      break;
    }

    const auto start = index++;

    if (ch == '\'' || ch == '"') {
      bool closed{};

      while (index < line.size()) {
        const char next = line[index++];

        if (next == '\\') {
          if (index == line.size()) {
            return false;
          }

          ++index;
        } else if (next == ch) {
          closed = true;

          break;
        }
      }

      if (!closed) {
        return false;
      }

      tokens.push_back({line.substr(start, index - start), TokenKind::STRING});

      continue;
    }

    if (identifierByte(ch) || ch == '@' || ch == '$') {
      while (index < line.size() && identifierByte(line[index])) {
        ++index;
      }

      if (ch == '@' && index < line.size() && line[index] == '@') {
        ++index;

        while (index < line.size() && identifierByte(line[index])) {
          ++index;
        }
      }

      if (index < line.size() && (line[index] == '?' || line[index] == '!')) {
        ++index;
      }

      tokens.push_back({line.substr(start, index - start), digit(ch) ? TokenKind::NUMBER : TokenKind::WORD});

      continue;
    }

    // Heredocs, percent literals, regex literals and multiple statements need a
    // Ruby parser. Refusing them is preferable to guessing a closing `end`.
    if (ch == '%' || ch == '`' || ch == ';' || (ch == '<' && index < line.size() && line[index] == '<')) {
      return false;
    }

    if (ch == '/') {
      if (tokens.empty() ||
          (tokens.back().kind == TokenKind::SYMBOL && tokens.back().text != ")" && tokens.back().text != "]")) {
        return false;
      }
    }

    if (std::string_view("()[]{}.,:+-*/=<>!&|^~?:").find(ch) == std::string_view::npos) {
      return false;
    }

    if (ch == '(' || ch == '[' || ch == '{') {
      brackets.push_back(ch);
    } else if (ch == ')' || ch == ']' || ch == '}') {
      const char expected = ch == ')' ? '(' : ch == ']' ? '[' : '{';

      if (brackets.empty() || brackets.back() != expected) {
        return false;
      }

      brackets.pop_back();
    }

    tokens.push_back({line.substr(start, 1), TokenKind::SYMBOL});
  }

  return brackets.empty();
}

bool isWord(const Token &token, std::string_view word) {
  return token.kind == TokenKind::WORD && token.text == word;
}

bool definition(const std::vector<Token> &tokens) {
  if (tokens.size() < 2) {
    return false;
  }

  if (isWord(tokens[0], "class") || isWord(tokens[0], "module")) {
    return tokens[1].kind == TokenKind::WORD && asciiIdentifier(tokens[1].text, true);
  }

  if (!isWord(tokens[0], "def")) {
    return false;
  }

  auto name = tokens[1].text;

  if (name.ends_with('?') || name.ends_with('!')) {
    name.remove_suffix(1);
  }

  if (!asciiIdentifier(name)) {
    return false;
  }

  // Support receiver-qualified names such as def Friend.our_common_friend.
  if (tokens.size() > 2 && tokens[2].text == ".") {
    if (tokens.size() < 4 || !asciiIdentifier(tokens[3].text)) {
      return false;
    }
  }

  // Endless definitions do not pair with `end`; leave them to explicit markup.
  return std::ranges::none_of(tokens, [](const Token &token) {
    return token.text == "=";
  });
}

bool adjacentWords(std::string_view previous, std::string_view current) {
  constexpr std::array PREFIXES = {"not",   "and",   "or",   "def",  "class", "module", "if",    "unless",
                                   "while", "until", "case", "when", "for",   "in",     "elsif", "rescue"};
  constexpr std::array SUFFIXES = {"do", "then", "if", "unless", "while", "until", "and", "or", "not", "in"};

  return std::ranges::find(PREFIXES, previous) != PREFIXES.end() ||
         std::ranges::find(SUFFIXES, current) != SUFFIXES.end();
}

bool codeShaped(const std::vector<Token> &tokens) {
  if (tokens.empty()) {
    return true;
  }

  const auto &first = tokens.front();

  if (first.kind == TokenKind::WORD && !first.text.empty() && static_cast<unsigned char>(first.text.front()) >= 128) {
    return false;
  }

  constexpr std::array COMMANDS = {"yield", "return", "break",       "next",        "redo",
                                   "retry", "super",  "puts",        "print",       "printf",
                                   "p",     "raise",  "attr_reader", "attr_writer", "attr_accessor"};
  const bool command = first.kind == TokenKind::WORD && std::ranges::find(COMMANDS, first.text) != COMMANDS.end();
  const bool punctuation = std::ranges::any_of(tokens, [](const Token &token) {
    return token.kind == TokenKind::SYMBOL && token.text != ",";
  });

  const bool structural = isWord(first, "if") || isWord(first, "unless") || isWord(first, "case") ||
                          isWord(first, "begin") || isWord(first, "while") || isWord(first, "until") ||
                          isWord(first, "for") || isWord(first, "else") || isWord(first, "elsif") ||
                          isWord(first, "when") || isWord(first, "rescue") || isWord(first, "ensure");

  if (!command && !punctuation && !structural && !definition(tokens)) {
    return false;
  }

  // A sentence with punctuation is still prose. Unicode tokens are accepted
  // only as operands adjoining punctuation in an otherwise ASCII-shaped line.
  for (std::size_t index = 0; index < tokens.size(); ++index) {
    const auto &token = tokens[index];

    if (token.kind != TokenKind::WORD) {
      continue;
    }

    const bool unicode = std::ranges::any_of(token.text, [](char ch) {
      return static_cast<unsigned char>(ch) >= 128;
    });

    if (unicode && (index == 0 || tokens[index - 1].kind != TokenKind::SYMBOL ||
                    (index + 1 < tokens.size() && tokens[index + 1].kind == TokenKind::WORD))) {
      return false;
    }

    if (!command && index && tokens[index - 1].kind == TokenKind::WORD &&
        !adjacentWords(tokens[index - 1].text, token.text)) {
      return false;
    }
  }

  return true;
}

struct Balance {
  std::size_t depth{};
  std::size_t nonemptyLines{};
  std::size_t lines{};
  bool started{};
  bool complete{};
};

bool acceptLine(std::string_view line, Balance &balance) {
  std::vector<Token> tokens;

  if (!tokenize(line, tokens) || ++balance.lines > MAX_RANGE_LINES) {
    return false;
  }

  if (tokens.empty()) {
    return true;
  }

  if (balance.complete) {
    return false;
  }

  ++balance.nonemptyLines;

  if (!balance.started) {
    if (!definition(tokens)) {
      return false;
    }

    balance.started = true;
  }

  const auto &first = tokens.front();

  const bool startsDefinition = definition(tokens);
  const bool control = isWord(first, "if") || isWord(first, "unless") || isWord(first, "case") ||
                       isWord(first, "begin") || isWord(first, "while") || isWord(first, "until") ||
                       isWord(first, "for");
  const bool end = isWord(first, "end");

  if (end) {
    if (tokens.size() != 1 || balance.depth == 0) {
      return false;
    }

    --balance.depth;
    balance.complete = balance.depth == 0;

    return true;
  }

  if (!codeShaped(tokens)) {
    return false;
  }

  // Keywords inside quoted strings/comments are absent from these tokens.
  // Reject unsupported inline closers rather than completing a partial range.
  for (const auto &token : tokens) {
    if (isWord(token, "end")) {
      return false;
    }
  }

  if (startsDefinition || control) {
    ++balance.depth;
  }

  const auto doCount = std::ranges::count_if(tokens, [](const Token &token) {
    return isWord(token, "do");
  });

  if (doCount > 1 || (doCount && startsDefinition)) {
    return false;
  }

  if (doCount && !(isWord(first, "while") || isWord(first, "until") || isWord(first, "for"))) {
    ++balance.depth;
  }

  return true;
}

bool acceptParagraph(std::string_view probe, Balance &balance) {
  std::size_t offset{};

  while (offset <= probe.size()) {
    const auto end = probe.find('\n', offset);
    const auto length = end == std::string_view::npos ? probe.size() - offset : end - offset;

    if (!acceptLine(probe.substr(offset, length), balance)) {
      return false;
    }

    if (end == std::string_view::npos) {
      break;
    }

    offset = end + 1;
  }

  return true;
}

struct Range {
  std::vector<MarkupNode> paragraphs;
  MarkupNode last;
  bool complete{};
};

Range inferRange(MarkupNode start, MarkupNode root, std::string firstProbe, Budget &budget) {
  Range range;
  Balance balance;
  std::size_t bytes{};
  auto node = start;

  while (node && budget.bytes && budget.nodes) {
    if (node.isText()) {
      const auto text = node.text();

      if (text.size() > budget.bytes) {
        budget.bytes = 0;

        break;
      }

      budget.bytes -= text.size();

      if (!std::ranges::all_of(text, whitespace)) {
        break;
      }
    } else if (node.isSemanticElement() && node.name() == "br" && !node.firstChild() && !explicitLanguage(node)) {
      // Publisher paragraph gaps do not change the logical Ruby balance.
    } else if (node.isSemanticElement() && node.name() == "p") {
      range.last = node;

      if (range.paragraphs.size() == MAX_RANGE_PARAGRAPHS) {
        break;
      }

      std::string probe;

      if (node == start) {
        probe = std::move(firstProbe);
      } else if (!paragraphProbe(node, probe, budget)) {
        break;
      }

      if (probe.size() > MAX_RANGE_BYTES - bytes) {
        break;
      }

      bytes += probe.size();
      range.paragraphs.push_back(node);

      if (!acceptParagraph(probe, balance) || (!balance.started && range.paragraphs.size() == 1)) {
        break;
      }

      if (balance.complete) {
        range.complete = balance.nonemptyLines >= 2;

        break;
      }
    } else {
      break;
    }

    if (node == root) {
      break;
    }

    node = node.nextSibling();

    if (node && !budget.visit()) {
      break;
    }
  }

  return range;
}

MarkupNode afterSubtree(MarkupNode node, MarkupNode root, std::size_t &depth) {
  while (node && node != root && !node.nextSibling()) {
    node = node.parent();
    --depth;
  }

  return node && node != root ? node.nextSibling() : MarkupNode{};
}
} // namespace

InferredCodeRegions inferRubyParagraphRegions(MarkupNode root, BlockWriter &writer) {
  InferredCodeRegions result;
  Budget budget;

  auto node = root;
  std::size_t depth{};

  while (node && budget.bytes && budget.visit()) {
    if (node.isElement() && (!node.isSemanticElement() || semanticCode(node.name()) || explicitLanguage(node))) {
      node = afterSubtree(node, root, depth);

      continue;
    }

    if (node.isSemanticElement() && node.name() == "p") {
      std::string probe;

      if (paragraphProbe(node, probe, budget)) {
        auto range = inferRange(node, root, std::move(probe), budget);

        if (range.complete) {
          const auto group = writer.nextCodeGroup();

          for (const auto paragraph : range.paragraphs) {
            result.emplace(paragraph.identity(), group);
          }
        }

        // Consume examined paragraphs even on failure. A failed outer range
        // cannot trigger quadratic rescans from its nested definition seeds.
        node = afterSubtree(range.last ? range.last : node, root, depth);
      } else {
        node = afterSubtree(node, root, depth);
      }

      continue;
    }

    if (node.firstChild() && depth < MAX_SOURCE_DEPTH) {
      ++depth;
      node = node.firstChild();
    } else {
      node = afterSubtree(node, root, depth);
    }
  }

  return result;
}
} // namespace reader::formats
