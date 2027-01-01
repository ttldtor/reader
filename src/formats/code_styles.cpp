// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "code_styles.hpp"
#include "markup_node.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <lexbor/css/css.h>
#include <lexbor/css/declaration.h>
#include <map>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace reader::formats {
namespace {
void checkStatus(lxb_status_t status) {
  if (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION) {
    throw std::bad_alloc{};
  }

  if (status != LXB_STATUS_OK) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Publisher CSS parser failed");
  }
}

struct DestroyParser {
  void operator()(lxb_css_parser_t *parser) const {
    lxb_css_parser_destroy(parser, true);
  }
};

struct DestroySheet {
  void operator()(lxb_css_stylesheet_t *sheet) const {
    lxb_css_stylesheet_destroy(sheet, true);
  }
};

struct DestroyMemory {
  void operator()(lxb_css_memory_t *memory) const {
    lxb_css_memory_destroy(memory, true);
  }
};

struct DestroyTokenizer {
  void operator()(lxb_css_syntax_tokenizer_t *tokenizer) const {
    lxb_css_syntax_tokenizer_destroy(tokenizer);
  }
};

using Parser = std::unique_ptr<lxb_css_parser_t, DestroyParser>;
using Sheet = std::unique_ptr<lxb_css_stylesheet_t, DestroySheet>;
using Memory = std::unique_ptr<lxb_css_memory_t, DestroyMemory>;
using Tokenizer = std::unique_ptr<lxb_css_syntax_tokenizer_t, DestroyTokenizer>;

Memory createMemory(std::size_t initialCount) {
  Memory memory(lxb_css_memory_create());

  if (!memory) {
    throw std::bad_alloc{};
  }

  checkStatus(lxb_css_memory_init(memory.get(), initialCount));

  return memory;
}

Parser createParser() {
  Parser parser(lxb_css_parser_create());

  if (!parser) {
    throw std::bad_alloc{};
  }

  checkStatus(lxb_css_parser_init(parser.get(), nullptr));

  return parser;
}

std::string_view stringView(const lexbor_str_t &value) {
  return value.length ? std::string_view(reinterpret_cast<const char *>(value.data), value.length) : std::string_view{};
}

char asciiLower(char value) {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}

std::string folded(std::string_view value) {
  std::string result(value);

  std::ranges::transform(result, result.begin(), asciiLower);

  return result;
}

struct Budget {
  CodeStyleLimits limits;
  std::size_t bytes{}, rules{}, steps{};

  static void consume(std::size_t &used, std::size_t amount, std::size_t limit) {
    if (amount > limit - used) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Publisher CSS resource limit exceeded");
    }

    used += amount;
  }

  void sharedStep(std::size_t count) {
    if (limits.sharedWorkRemaining) {
      if (count > *limits.sharedWorkRemaining) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Publisher CSS shared work limit exceeded");
      }

      *limits.sharedWorkRemaining -= count;
    }
  }

  void step(std::size_t count = 1) {
    sharedStep(count);
    consume(steps, count, limits.maxMatchSteps);
  }
};

inline constexpr std::string_view FONT_MARKER = "--rdr-font";

// Use Lexbor tokens for the preflight too: braces/commas in strings, escaped
// identifiers and comments must never be mistaken for a homemade CSS grammar.
std::string preflight(std::string_view css, Budget &budget, bool declarations) {
  Budget::consume(budget.bytes, css.size(), budget.limits.maxBytes);
  budget.sharedStep(css.size());

  std::string prepared(css);
  Tokenizer tokenizer(lxb_css_syntax_tokenizer_create());

  if (!tokenizer) {
    throw std::bad_alloc{};
  }

  checkStatus(lxb_css_syntax_tokenizer_init(tokenizer.get()));
  lxb_css_syntax_tokenizer_buffer_set(tokenizer.get(), reinterpret_cast<const lxb_char_t *>(css.data()), css.size());

  std::size_t depth{};
  std::optional<std::size_t> selectorBegin;
  std::optional<std::pair<std::size_t, std::size_t>> property;
  bool fontProperty{};

  for (;;) {
    budget.step();

    const auto *token = lxb_css_syntax_token(tokenizer.get());

    if (!token) {
      checkStatus(tokenizer->status);
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Publisher CSS tokenization failed");
    }

    const auto type = token->type;

    if (type == LXB_CSS_SYNTAX_TOKEN__EOF) {
      break;
    }

    if (type != LXB_CSS_SYNTAX_TOKEN_WHITESPACE && type != LXB_CSS_SYNTAX_TOKEN_COMMENT) {
      if (property && type == LXB_CSS_SYNTAX_TOKEN_COLON) {
        const auto [begin, length] = *property;
        const auto replacement = fontProperty ? FONT_MARKER : std::string_view("--");

        // The pinned typed font-family parser reports a false allocation failure
        // for valid multiword names. Its generic/custom declaration path is sound.
        // Rename privately, and neutralize original custom names to prevent marker
        // collisions. All copied bytes keep the same offsets as the author input.
        std::fill_n(prepared.begin() + static_cast<std::ptrdiff_t>(begin), length, ' ');
        std::copy(replacement.begin(), replacement.end(), prepared.begin() + static_cast<std::ptrdiff_t>(begin));
      }

      property.reset();

      if (type == LXB_CSS_SYNTAX_TOKEN_IDENT && (declarations || depth != 0)) {
        const auto *ident = lxb_css_syntax_token_ident(token);
        const std::string_view name(reinterpret_cast<const char *>(ident->data), ident->length);
        const bool font = std::ranges::equal(name, std::string_view("font-family"), {}, asciiLower, asciiLower);

        if (font || name.starts_with("--")) {
          property = std::pair{
            static_cast<std::size_t>(token->types.base.begin - reinterpret_cast<const lxb_char_t *>(css.data())),
            token->types.base.length};
          fontProperty = font;
        }
      }
    }

    if (!declarations && depth == 0) {
      const auto offset =
        static_cast<std::size_t>(token->types.base.begin - reinterpret_cast<const lxb_char_t *>(css.data()));

      const bool boundary = type == LXB_CSS_SYNTAX_TOKEN_LC_BRACKET || type == LXB_CSS_SYNTAX_TOKEN_SEMICOLON ||
                            type == LXB_CSS_SYNTAX_TOKEN_COMMA;

      if (!selectorBegin && !boundary && type != LXB_CSS_SYNTAX_TOKEN_WHITESPACE &&
          type != LXB_CSS_SYNTAX_TOKEN_COMMENT) {
        selectorBegin = offset;
      }

      const auto selectorEnd = boundary ? offset : offset + token->types.base.length;

      if (selectorBegin && selectorEnd - *selectorBegin > budget.limits.maxSelectorBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Publisher CSS selector limit exceeded");
      }

      if (boundary) {
        selectorBegin.reset();
      }

      if (type == LXB_CSS_SYNTAX_TOKEN_COMMA) {
        Budget::consume(budget.rules, 1, budget.limits.maxRules);
      }
    }

    if (type == LXB_CSS_SYNTAX_TOKEN_LC_BRACKET) {
      Budget::consume(budget.rules, 1, budget.limits.maxRules);
      ++depth;
    } else if (type == LXB_CSS_SYNTAX_TOKEN_RC_BRACKET && depth != 0) {
      --depth;
    }

    lxb_css_syntax_token_consume(tokenizer.get());
  }

  checkStatus(tokenizer->status);

  return prepared;
}

std::optional<bool> fontHint(std::string_view value, Budget &budget) {
  Tokenizer tokenizer(lxb_css_syntax_tokenizer_create());

  if (!tokenizer) {
    throw std::bad_alloc{};
  }

  checkStatus(lxb_css_syntax_tokenizer_init(tokenizer.get()));
  lxb_css_syntax_tokenizer_buffer_set(tokenizer.get(), reinterpret_cast<const lxb_char_t *>(value.data()),
                                      value.size());

  // Keep only enough decoded bytes to match the supported family names.
  constexpr std::size_t MAX_FAMILY_BYTES = std::string_view("courier new").size();
  std::array<char, MAX_FAMILY_BYTES> family{};
  std::size_t length{}, names{};
  bool quoted{}, tooLong{}, monospace{};
  const auto append = [&](std::string_view part) {
    if (tooLong || part.size() > family.size() - length) {
      tooLong = true;
      return;
    }

    for (const char c : part) {
      family[length++] = asciiLower(c);
    }
  };
  const auto same = [&](std::string_view expected) {
    return !tooLong && std::string_view(family.data(), length) == expected;
  };

  for (;;) {
    budget.step();

    const auto *token = lxb_css_syntax_token(tokenizer.get());

    if (!token) {
      checkStatus(tokenizer->status);
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Publisher CSS font tokenization failed");
    }

    const auto type = token->type;

    if (type == LXB_CSS_SYNTAX_TOKEN_COMMA || type == LXB_CSS_SYNTAX_TOKEN__EOF) {
      if (names == 0) {
        return {};
      }

      monospace = monospace || same("courier") || same("courier new") || (!quoted && names == 1 && same("monospace"));
      length = names = 0;
      quoted = tooLong = false;

      if (type == LXB_CSS_SYNTAX_TOKEN__EOF) {
        checkStatus(tokenizer->status);

        return monospace;
      }
    } else if (type == LXB_CSS_SYNTAX_TOKEN_IDENT && !quoted) {
      const auto *ident = lxb_css_syntax_token_ident(token);
      const std::string_view name(reinterpret_cast<const char *>(ident->data), ident->length);
      const auto keyword = [&](std::string_view expected) {
        return std::ranges::equal(name, expected, {}, asciiLower, asciiLower);
      };

      if (keyword("inherit") || keyword("initial") || keyword("unset") || keyword("revert") ||
          keyword("revert-layer")) {
        return {};
      }

      if (names != 0) {
        append(" ");
      }

      ++names;
      append(name);
    } else if (type == LXB_CSS_SYNTAX_TOKEN_STRING && names == 0) {
      const auto *string = lxb_css_syntax_token_string(token);
      append({reinterpret_cast<const char *>(string->data), string->length});
      names = 1;
      quoted = true;
    } else if (type != LXB_CSS_SYNTAX_TOKEN_WHITESPACE && type != LXB_CSS_SYNTAX_TOKEN_COMMENT) {
      return {};
    }

    lxb_css_syntax_token_consume(tokenizer.get());
  }
}

template <class T> struct Specified {
  std::optional<T> value;
  bool important{};

  void apply(T next, bool priority) {
    if (!value || priority || !important) {
      value = next;
      important = priority;
    }
  }
};

// Publisher lengths are adapted to the existing proportional paragraph model,
// not browser pixels. A nominal 90-cell line is 45 em (two cells per em).
constexpr double NOMINAL_LINE_EMS = 45.0;
constexpr double CSS_PIXELS_PER_EM = 16.0;
constexpr double CSS_POINTS_PER_EM = 12.0;
constexpr double CELLS_PER_EM = 2.0;

std::optional<double> paragraphLength(const lxb_css_value_length_percentage_t &value, bool horizontal) {
  if (value.type == LXB_CSS_VALUE__PERCENTAGE) {
    const auto fraction = value.u.percentage.num / 100.0;

    return horizontal && std::isfinite(fraction) ? std::optional(fraction) : std::nullopt;
  }

  // Lexbor represents valid unitless CSS zero as NUMBER rather than LENGTH.
  if (value.type == LXB_CSS_VALUE__NUMBER)
    return value.u.length.num == 0 ? std::optional(0.0) : std::nullopt;

  if (value.type != LXB_CSS_VALUE__LENGTH || !std::isfinite(value.u.length.num))
    return std::nullopt;

  double ems{};

  // Lexbor declares unit ids separately from its sentinel-only enum.
  switch (static_cast<lxb_css_type_t>(value.u.length.unit)) {
  case LXB_CSS_UNIT_EM:
  case LXB_CSS_UNIT_REM:
    ems = value.u.length.num;
    break;
  case LXB_CSS_UNIT_PX:
    ems = value.u.length.num / CSS_PIXELS_PER_EM;
    break;
  case LXB_CSS_UNIT_PT:
    ems = value.u.length.num / CSS_POINTS_PER_EM;
    break;
  case LXB_CSS_UNIT_CH:
    ems = value.u.length.num / CELLS_PER_EM;
    break;
  default:
    if (value.u.length.num != 0)
      return std::nullopt;
  }

  const auto result = horizontal ? ems / NOMINAL_LINE_EMS : ems;

  if (!std::isfinite(result) || (!horizontal && result < 0))
    return std::nullopt;

  return result;
}

struct Declarations {
  Specified<StyleWhiteSpace> whiteSpace;
  Specified<bool> monospace;
  Specified<double> firstLineIndent, spaceBefore, spaceAfter, leftInset, rightInset;

  bool empty() const {
    return !whiteSpace.value && !monospace.value && !firstLineIndent.value && !spaceBefore.value && !spaceAfter.value &&
           !leftInset.value && !rightInset.value;
  }
};

Declarations declarationValues(const lxb_css_rule_declaration_list_t *list, Budget &budget) {
  Declarations values;

  for (auto *rule = list ? list->first : nullptr; rule; rule = rule->next) {
    budget.step();

    if (rule->type != LXB_CSS_RULE_DECLARATION) {
      continue;
    }

    const auto *declaration = lxb_css_rule_declaration(rule);

    if (declaration->type == LXB_CSS_PROPERTY_WHITE_SPACE && declaration->u.white_space) {
      const auto type = declaration->u.white_space->type;
      std::optional<StyleWhiteSpace> value;

      if (type == LXB_CSS_WHITE_SPACE_NORMAL) {
        value = StyleWhiteSpace::NORMAL;
      } else if (type == LXB_CSS_WHITE_SPACE_PRE) {
        value = StyleWhiteSpace::PRE;
      } else if (type == LXB_CSS_WHITE_SPACE_PRE_WRAP) {
        value = StyleWhiteSpace::PRE_WRAP;
      }

      if (value) {
        values.whiteSpace.apply(*value, declaration->important);
      }
    } else if (declaration->type == LXB_CSS_PROPERTY_TEXT_INDENT && declaration->u.text_indent) {
      const auto &indent = *declaration->u.text_indent;

      if (indent.hanging == LXB_CSS_VALUE__UNDEF && indent.each_line == LXB_CSS_VALUE__UNDEF) {
        if (const auto value = paragraphLength(indent.length, true))
          values.firstLineIndent.apply(*value, declaration->important);
      }
    } else if (declaration->type == LXB_CSS_PROPERTY_MARGIN_LEFT && declaration->u.margin_left) {
      if (const auto value = paragraphLength(*declaration->u.margin_left, true))
        values.leftInset.apply(*value, declaration->important);
    } else if (declaration->type == LXB_CSS_PROPERTY_MARGIN_RIGHT && declaration->u.margin_right) {
      if (const auto value = paragraphLength(*declaration->u.margin_right, true))
        values.rightInset.apply(*value, declaration->important);
    } else if (declaration->type == LXB_CSS_PROPERTY_MARGIN_TOP && declaration->u.margin_top) {
      if (const auto value = paragraphLength(*declaration->u.margin_top, false))
        values.spaceBefore.apply(*value, declaration->important);
    } else if (declaration->type == LXB_CSS_PROPERTY_MARGIN_BOTTOM && declaration->u.margin_bottom) {
      if (const auto value = paragraphLength(*declaration->u.margin_bottom, false))
        values.spaceAfter.apply(*value, declaration->important);
    } else if (declaration->type == LXB_CSS_PROPERTY_MARGIN && declaration->u.margin) {
      if (const auto value = paragraphLength(declaration->u.margin->top, false))
        values.spaceBefore.apply(*value, declaration->important);
      // Omitted shorthand components remain UNDEF in Lexbor's specified values.
      // For both one- and two-value margin syntax, bottom repeats top.
      const auto &margin = *declaration->u.margin;
      const auto &right = margin.right.type == LXB_CSS_VALUE__UNDEF ? margin.top : margin.right;
      const auto &left = margin.left.type == LXB_CSS_VALUE__UNDEF ? right : margin.left;
      if (const auto value = paragraphLength(left, true))
        values.leftInset.apply(*value, declaration->important);
      if (const auto value = paragraphLength(right, true))
        values.rightInset.apply(*value, declaration->important);
      const auto &bottom = margin.bottom.type == LXB_CSS_VALUE__UNDEF ? margin.top : margin.bottom;

      if (const auto value = paragraphLength(bottom, false))
        values.spaceAfter.apply(*value, declaration->important);
    } else if (declaration->type == LXB_CSS_PROPERTY__CUSTOM && declaration->u.custom &&
               stringView(declaration->u.custom->name) == FONT_MARKER) {
      const auto hint = fontHint(stringView(declaration->u.custom->value), budget);

      if (hint) {
        values.monospace.apply(*hint, declaration->important);
      }
    }
  }

  return values;
}

struct Selector {
  std::string tag;
  std::vector<std::string> ids, classes;
  std::array<std::size_t, 3> specificity{};
};

std::optional<Selector> compileSelector(const lxb_css_selector_list_t &list, Budget &budget) {
  Selector result;
  std::size_t bytes{};

  for (const auto *item = list.first; item; item = item->next) {
    budget.step();

    if ((item != list.first && item->combinator != LXB_CSS_SELECTOR_COMBINATOR_CLOSE) || item->ns.data != nullptr) {
      return {};
    }

    if (item->type != LXB_CSS_SELECTOR_TYPE_ELEMENT && item->type != LXB_CSS_SELECTOR_TYPE_ID &&
        item->type != LXB_CSS_SELECTOR_TYPE_CLASS) {
      return {};
    }

    const auto name = stringView(item->name);

    Budget::consume(bytes, name.size(), budget.limits.maxSelectorBytes);

    if (item->type == LXB_CSS_SELECTOR_TYPE_ELEMENT) {
      result.tag = name;
      ++result.specificity[2];
    } else if (item->type == LXB_CSS_SELECTOR_TYPE_ID) {
      result.ids.emplace_back(name);
      ++result.specificity[0];
    } else {
      result.classes.emplace_back(name);
      ++result.specificity[1];
    }
  }

  return list.first ? std::optional(std::move(result)) : std::nullopt;
}

struct Rule {
  Selector selector;
  Declarations declarations;
};

using Index = std::map<std::string, std::vector<std::size_t>, std::less<>>;
using Priority = std::tuple<bool, bool, std::array<std::size_t, 3>, std::size_t>;

template <class T> struct Winner {
  std::optional<T> value;
  Priority priority{};

  void apply(const Specified<T> &next, const Selector &selector, std::size_t order, bool inlineStyle = false) {
    const Priority incoming{next.important, inlineStyle, selector.specificity, order};

    if (next.value && (!value || incoming >= priority)) {
      value = next.value;
      priority = incoming;
    }
  }
};

bool classContains(std::string_view classes, std::string_view name, Budget &budget) {
  budget.step(classes.size());

  while (!classes.empty()) {
    budget.step();

    const auto start = classes.find_first_not_of(" \t\r\n\f");

    if (start == std::string_view::npos) {
      break;
    }

    classes.remove_prefix(start);

    const auto end = classes.find_first_of(" \t\r\n\f");
    const auto token = classes.substr(0, end);

    budget.step(std::min(token.size(), name.size()));

    if (token == name) {
      return true;
    }

    classes.remove_prefix(end == std::string_view::npos ? classes.size() : end);
  }

  return false;
}

bool matches(const Selector &selector, MarkupNode node, std::string_view tag, std::string_view id,
             std::string_view classes, Budget &budget) {
  budget.step();

  if (!selector.tag.empty()) {
    budget.step(std::min(selector.tag.size(), tag.size()));

    const bool same =
      node.isHtml() ? std::ranges::equal(selector.tag, tag, {}, asciiLower, asciiLower) : selector.tag == tag;

    if (!same) {
      return false;
    }
  }

  for (const auto &expected : selector.ids) {
    budget.step(std::min(expected.size(), id.size()));

    if (expected != id) {
      return false;
    }
  }

  for (const auto &expected : selector.classes) {
    if (!classContains(classes, expected, budget)) {
      return false;
    }
  }

  return true;
}
} // namespace

struct CodeStyles::Impl {
  Budget budget;
  std::vector<Rule> rules;
  Index tags, ids, classes;

  explicit Impl(CodeStyleLimits limits) : budget{limits} {
  }

  void add(Rule rule) {
    const auto index = rules.size();
    const auto &selector = rule.selector;
    auto *target = !selector.ids.empty() ? &ids : !selector.classes.empty() ? &classes : &tags;
    std::string key = !selector.ids.empty()       ? selector.ids.front()
                      : !selector.classes.empty() ? selector.classes.front()
                                                  : folded(selector.tag);

    rules.push_back(std::move(rule));
    (*target)[std::move(key)].push_back(index);
  }
};

CodeStyles::CodeStyles(CodeStyleLimits limits) : impl(std::make_unique<Impl>(limits)) {
}

CodeStyles::~CodeStyles() = default;

CodeStyles::CodeStyles(CodeStyles &&) noexcept = default;

CodeStyles &CodeStyles::operator=(CodeStyles &&) noexcept = default;

void CodeStyles::append(std::string_view css) {
  if (css.empty()) {
    return;
  }

  const auto prepared = preflight(css, impl->budget, false);

  // Keep ownership even if Lexbor fails to allocate the sheet from the pool.
  constexpr std::size_t INITIAL_STYLESHEET_OBJECTS = 1024;

  auto memory = createMemory(INITIAL_STYLESHEET_OBJECTS);
  Sheet sheet(lxb_css_stylesheet_create(memory.get()));

  if (!sheet) {
    throw std::bad_alloc{};
  }

  auto parser = createParser();

  checkStatus(lxb_css_stylesheet_parse(
    sheet.get(), parser.get(), reinterpret_cast<const lxb_char_t *>(prepared.data()), prepared.size()));

  if (!sheet->root || sheet->root->type != LXB_CSS_RULE_LIST) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Publisher CSS stylesheet parse failed");
  }

  std::vector<Rule> staged;

  for (auto *rule = lxb_css_rule_list(sheet->root)->first; rule; rule = rule->next) {
    impl->budget.step();

    if (rule->type != LXB_CSS_RULE_STYLE) {
      continue;
    }

    const auto *style = lxb_css_rule_style(rule);
    const auto values = declarationValues(style->declarations, impl->budget);

    if (values.empty()) {
      continue;
    }

    for (const auto *list = style->selector; list; list = list->next) {
      const auto selector = compileSelector(*list, impl->budget);

      if (selector) {
        staged.push_back({*selector, values});
      }
    }
  }

  for (auto &rule : staged) {
    impl->add(std::move(rule));
  }
}

CodeStyle CodeStyles::evaluate(MarkupNode node) {
  if (!node || !node.isElement()) {
    return {};
  }

  const auto tag = node.name();
  const auto id = node.attribute("id");
  const auto classes = node.attribute("class");

  impl->budget.step(tag.size());
  impl->budget.step(id.size());
  impl->budget.step(classes.size());

  Winner<StyleWhiteSpace> whiteSpace;
  Winner<bool> monospace;
  Winner<double> firstLineIndent, spaceBefore, spaceAfter, leftInset, rightInset;

  const auto applyIndex = [&](const Index &index, std::string_view key) {
    impl->budget.step();

    const auto found = index.find(key);

    if (found == index.end()) {
      return;
    }

    for (const auto position : found->second) {
      const auto &rule = impl->rules[position];

      if (matches(rule.selector, node, tag, id, classes, impl->budget)) {
        whiteSpace.apply(rule.declarations.whiteSpace, rule.selector, position);
        monospace.apply(rule.declarations.monospace, rule.selector, position);
        firstLineIndent.apply(rule.declarations.firstLineIndent, rule.selector, position);
        spaceBefore.apply(rule.declarations.spaceBefore, rule.selector, position);
        spaceAfter.apply(rule.declarations.spaceAfter, rule.selector, position);
        leftInset.apply(rule.declarations.leftInset, rule.selector, position);
        rightInset.apply(rule.declarations.rightInset, rule.selector, position);
      }
    }
  };

  applyIndex(impl->tags, folded(tag));
  applyIndex(impl->ids, id);

  auto rest = classes;

  while (!rest.empty()) {
    const auto start = rest.find_first_not_of(" \t\r\n\f");

    if (start == std::string_view::npos) {
      break;
    }

    rest.remove_prefix(start);

    const auto end = rest.find_first_of(" \t\r\n\f");

    applyIndex(impl->classes, rest.substr(0, end));
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end);
  }

  const auto inlineCss = node.attribute("style");

  if (!inlineCss.empty()) {
    const auto prepared = preflight(inlineCss, impl->budget, true);

    constexpr std::size_t INITIAL_DECLARATIONS = 32;

    auto memory = createMemory(INITIAL_DECLARATIONS);
    auto parser = createParser();
    lxb_css_parser_memory_set(parser.get(), memory.get());

    const auto *list = lxb_css_declaration_list_parse(
      parser.get(), reinterpret_cast<const lxb_char_t *>(prepared.data()), prepared.size());

    checkStatus(parser->status);

    if (!list) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Publisher CSS inline declaration parse failed");
    }

    const auto values = declarationValues(list, impl->budget);

    const Selector inlineSelector;

    whiteSpace.apply(values.whiteSpace, inlineSelector, 0, true);
    monospace.apply(values.monospace, inlineSelector, 0, true);
    firstLineIndent.apply(values.firstLineIndent, inlineSelector, 0, true);
    spaceBefore.apply(values.spaceBefore, inlineSelector, 0, true);
    spaceAfter.apply(values.spaceAfter, inlineSelector, 0, true);
    leftInset.apply(values.leftInset, inlineSelector, 0, true);
    rightInset.apply(values.rightInset, inlineSelector, 0, true);
  }

  return {whiteSpace.value, monospace.value, firstLineIndent.value, spaceBefore.value,
          spaceAfter.value, leftInset.value, rightInset.value};
}
} // namespace reader::formats
