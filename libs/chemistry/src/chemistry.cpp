// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>
#include <reader_chemistry/reader_chemistry.hpp>
#include <string>

namespace reader_chemistry {
namespace {
constexpr std::size_t MAX_INPUT_BYTES = 4096;
constexpr std::size_t MAX_ITEMS = 128;
constexpr std::size_t TRANSLATION_FACTOR = 5;
constexpr double MIN_FONT_HEIGHT = 4;
constexpr double MAX_FONT_HEIGHT = 128;
constexpr double SCRIPT_PADDING = 4;
constexpr double BOND_LENGTH_EM = 2;
constexpr double STROKE_EM = 0.055;
constexpr double INSET_FRACTION = 0.14;
constexpr double END_TRIM_FRACTION = 0.22;
constexpr double AROMATIC_RADIUS_FRACTION = 0.58;
constexpr std::size_t CIRCLE_SEGMENTS = 64;
constexpr std::string_view ELEMENTS =
  " H He Li Be B C N O F Ne Na Mg Al Si P S Cl Ar K Ca Sc Ti V Cr Mn Fe Co Ni Cu Zn Ga Ge As Se Br Kr"
  " Rb Sr Y Zr Nb Mo Tc Ru Rh Pd Ag Cd In Sn Sb Te I Xe Cs Ba La Ce Pr Nd Pm Sm Eu Gd Tb Dy Ho Er Tm"
  " Yb Lu Hf Ta W Re Os Ir Pt Au Hg Tl Pb Bi Po At Rn Fr Ra Ac Th Pa U Np Pu Am Cm Bk Cf Es Fm Md No"
  " Lr Rf Db Sg Bh Hs Mt Ds Rg Cn Nh Fl Mc Lv Ts Og ";

bool whitespace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool digit(char c) {
  return c >= '0' && c <= '9';
}

bool knownElement(std::string_view symbol) {
  std::size_t at = 1;

  while (at < ELEMENTS.size()) {
    const auto end = ELEMENTS.find(' ', at);

    if (ELEMENTS.substr(at, end - at) == symbol)
      return true;

    at = end + 1;
  }

  return false;
}

std::string_view trim(std::string_view input) {
  while (!input.empty() && whitespace(input.front()))
    input.remove_prefix(1);

  while (!input.empty() && whitespace(input.back()))
    input.remove_suffix(1);

  return input;
}

std::expected<void, Error> sourceBounds(std::string_view input, std::size_t bytes, std::size_t items) {
  if (bytes == 0 || bytes > MAX_INPUT_BYTES || items == 0 || items > MAX_ITEMS || input.size() > bytes)
    return std::unexpected(Error::LIMIT);

  if (trim(input).empty())
    return std::unexpected(Error::INVALID_INPUT);

  return {};
}

bool validPreparation(const portals::drawing::Font &font, const std::shared_ptr<portals::SourceBudget> &budget,
                      const Options &options) {
  return budget && font.valid() && options.maxWidth > 0 && options.maxHeight > 0 && std::isfinite(options.fontHeight) &&
         options.fontHeight >= MIN_FONT_HEIGHT && options.fontHeight <= MAX_FONT_HEIGHT;
}

Error sourceError(portals::SourceError error) {
  return error == portals::SourceError::NO_MEMORY ? Error::NO_MEMORY : Error::WOULD_BLOCK;
}

Error drawingError(portals::drawing::Error error) {
  using Drawing = portals::drawing::Error;

  switch (error) {
  case Drawing::INVALID_ARGUMENT:
    return Error::INVALID_INPUT;
  case Drawing::RESOURCE_LIMIT:
    return Error::LIMIT;
  case Drawing::WOULD_BLOCK:
    return Error::WOULD_BLOCK;
  case Drawing::ALLOCATION_FAILURE:
    return Error::NO_MEMORY;
  case Drawing::CANCELLED:
    return Error::CANCELLED;
  case Drawing::UNSUPPORTED_GLYPH:
    return Error::UNSUPPORTED;
  case Drawing::RASTER_FAILURE:
    return Error::DRAWING_FAILURE;
  }

  return Error::DRAWING_FAILURE;
}

// Validation and translation share one parser. A null destination never allocates.
class FormulaParser {
public:
  FormulaParser(std::string_view input, std::size_t maxItems, std::string *output = nullptr, std::stop_token stop = {})
      : input_(trim(input)), maxItems_(maxItems), output_(output), stop_(stop) {
  }

  std::expected<void, Error> parse() {
    std::size_t items = 0;

    while (at_ < input_.size() && input_[at_] != '^') {
      if (stop_.stop_requested())
        return std::unexpected(Error::CANCELLED);

      if (++items > maxItems_)
        return std::unexpected(Error::LIMIT);

      const auto begin = at_;

      if (input_[at_] < 'A' || input_[at_] > 'Z')
        return std::unexpected(Error::UNSUPPORTED);

      ++at_;

      if (at_ < input_.size() && input_[at_] >= 'a' && input_[at_] <= 'z')
        ++at_;

      const auto symbol = input_.substr(begin, at_ - begin);

      if (!knownElement(symbol))
        return std::unexpected(Error::UNSUPPORTED);

      append(symbol);

      if (at_ < input_.size() && (digit(input_[at_]) || input_[at_] == '_')) {
        const bool explicitIndex = input_[at_] == '_';

        if (explicitIndex)
          ++at_;

        const bool braces = at_ < input_.size() && input_[at_] == '{';

        if (braces)
          ++at_;

        const auto count = number();

        if (count.empty())
          return std::unexpected(Error::INVALID_INPUT);

        if (braces && !take('}'))
          return std::unexpected(Error::INVALID_INPUT);

        append("_{");
        append(count);
        append("}");
      }
    }

    if (items == 0)
      return std::unexpected(Error::INVALID_INPUT);

    if (take('^')) {
      if (++items > maxItems_)
        return std::unexpected(Error::LIMIT);

      const bool braces = take('{');
      const auto begin = at_;

      if (at_ < input_.size() && digit(input_[at_]) && number().empty())
        return std::unexpected(Error::INVALID_INPUT);

      if (at_ == input_.size() || (input_[at_] != '+' && input_[at_] != '-'))
        return std::unexpected(Error::INVALID_INPUT);

      ++at_;
      const auto charge = input_.substr(begin, at_ - begin);

      if (braces && !take('}'))
        return std::unexpected(Error::INVALID_INPUT);

      append("^{");
      append(charge);
      append("}");
    }

    if (at_ != input_.size())
      return std::unexpected(Error::UNSUPPORTED);

    return {};
  }

private:
  bool take(char c) {
    if (at_ == input_.size() || input_[at_] != c)
      return false;

    ++at_;

    return true;
  }

  std::string_view number() {
    const auto begin = at_;

    while (at_ < input_.size() && digit(input_[at_]))
      ++at_;

    if (begin == at_ || input_[begin] == '0')
      return {};

    return input_.substr(begin, at_ - begin);
  }

  void append(std::string_view text) {
    if (output_)
      output_->append(text);
  }

  std::string_view input_;
  std::size_t maxItems_{};
  std::size_t at_{};
  std::string *output_{};
  std::stop_token stop_;
};

class RingParser {
public:
  explicit RingParser(std::string_view input) : input_(input) {
  }

  std::expected<Ring, Error> parse() {
    Ring result;

    if (!take('*'))
      return std::unexpected(Error::UNSUPPORTED);

    result.aromatic = take('*');

    if (!take('6'))
      return std::unexpected(Error::UNSUPPORTED);

    if (!take('('))
      return std::unexpected(Error::INVALID_INPUT);

    for (auto &bond : result.bonds) {
      skipWhitespace();

      if (at_ == input_.size())
        return std::unexpected(Error::INVALID_INPUT);

      const char token = input_[at_++];

      if (token != '-' && token != '=')
        return std::unexpected(token == ')' ? Error::INVALID_INPUT : Error::UNSUPPORTED);

      bond = token == '=' ? BondOrder::DOUBLE : BondOrder::SINGLE;

      if (result.aromatic && bond != BondOrder::SINGLE)
        return std::unexpected(Error::UNSUPPORTED);
    }

    if (!take(')'))
      return std::unexpected(Error::INVALID_INPUT);

    skipWhitespace();

    if (at_ != input_.size())
      return std::unexpected(Error::UNSUPPORTED);

    return result;
  }

private:
  void skipWhitespace() {
    while (at_ < input_.size() && whitespace(input_[at_]))
      ++at_;
  }

  bool take(char c) {
    skipWhitespace();

    if (at_ == input_.size() || input_[at_] != c)
      return false;

    ++at_;

    return true;
  }

  std::string_view input_;
  std::size_t at_{};
};
} // namespace

std::expected<void, Error> validateChemicalFormula(std::string_view input, std::size_t maxInputBytes,
                                                   std::size_t maxItems) {
  auto bounds = sourceBounds(input, maxInputBytes, maxItems);

  if (!bounds)
    return bounds;

  return FormulaParser(input, maxItems).parse();
}

std::expected<Prepared, Error> prepareChemicalFormula(std::string_view input, const portals::drawing::Font &font,
                                                      std::shared_ptr<portals::SourceBudget> budget, Options options,
                                                      std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto valid = validateChemicalFormula(input, options.maxInputBytes, options.maxItems);

  if (!valid)
    return std::unexpected(valid.error());

  if (!validPreparation(font, budget, options))
    return std::unexpected(Error::LIMIT);

  // Each source digit can add at most three index delimiters. Reserve before
  // allocating and retain credit until the translated text has been destroyed.
  const auto capacity = input.size() * TRANSLATION_FACTOR;
  auto credit = budget->reserve({.bytes = capacity + 1 + sizeof(std::string)});

  if (!credit)
    return std::unexpected(sourceError(credit.error()));

  try {
    std::string translated;
    translated.reserve(capacity);
    auto parsed = FormulaParser(input, options.maxItems, &translated, stop).parse();

    if (!parsed)
      return std::unexpected(parsed.error());

    auto mathOptions = options;
    mathOptions.maxInputBytes = capacity;
    // One chemistry group expands to at most a text node, an index wrapper,
    // its grouped row and text. The charge adds another row/text pair.
    mathOptions.maxItems = 1 + options.maxItems * 6;

    return reader_math::prepareFormula(translated, font, std::move(budget), mathOptions, stop);
  } catch (const std::bad_alloc &) {
    return std::unexpected(Error::NO_MEMORY);
  }
}

std::expected<Ring, Error> parseStructure(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  auto bounds = sourceBounds(input, maxInputBytes, maxItems);

  if (!bounds)
    return std::unexpected(bounds.error());

  if (maxItems < Ring{}.bonds.size())
    return std::unexpected(Error::LIMIT);

  return RingParser(input).parse();
}

std::expected<void, Error> validateStructure(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  auto parsed = parseStructure(input, maxInputBytes, maxItems);

  if (!parsed)
    return std::unexpected(parsed.error());

  return {};
}

std::expected<Prepared, Error> prepareStructure(std::string_view input, const portals::drawing::Font &font,
                                                std::shared_ptr<portals::SourceBudget> budget, Options options,
                                                std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto ring = parseStructure(input, options.maxInputBytes, options.maxItems);

  if (!ring)
    return std::unexpected(ring.error());

  if (!validPreparation(font, budget, options))
    return std::unexpected(Error::LIMIT);

  const double radius = options.fontHeight * BOND_LENGTH_EM;
  const double stroke = std::max(1.0, options.fontHeight * STROKE_EM);
  const double padding = SCRIPT_PADDING + stroke;
  const double width = std::ceil(std::sqrt(3.0) * radius + padding * 2);
  const double height = std::ceil(radius * 2 + padding * 2);

  if (width > options.maxWidth || height > options.maxHeight)
    return std::unexpected(Error::LIMIT);

  const portals::drawing::Point center{width / 2, height / 2};
  std::array<portals::drawing::Point, 6> points;

  for (std::size_t i = 0; i < points.size(); ++i) {
    const double angle = -std::numbers::pi / 2 + i * std::numbers::pi / 3;
    points[i] = {center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)};
  }

  portals::drawing::Limits limits;
  limits.maxCommands = points.size() * 2 + CIRCLE_SEGMENTS;
  limits.maxTextBytes = 1;
  auto builder = portals::drawing::Builder::create(budget, limits);

  if (!builder)
    return std::unexpected(drawingError(builder.error()));

  for (std::size_t i = 0; i < points.size(); ++i) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto first = points[i];
    const auto last = points[(i + 1) % points.size()];
    auto drawn = builder->line(first, last, stroke, options.foreground);

    if (!drawn)
      return std::unexpected(drawingError(drawn.error()));

    if (ring->bonds[i] != BondOrder::DOUBLE)
      continue;

    const double dx = last.x - first.x, dy = last.y - first.y;
    // The selected normal points inward for these screen-coordinate vertices.
    const double nx = -dy * INSET_FRACTION, ny = dx * INSET_FRACTION;
    const portals::drawing::Point innerFirst{first.x + dx * END_TRIM_FRACTION + nx,
                                             first.y + dy * END_TRIM_FRACTION + ny};
    const portals::drawing::Point innerLast{last.x - dx * END_TRIM_FRACTION + nx, last.y - dy * END_TRIM_FRACTION + ny};
    drawn = builder->line(innerFirst, innerLast, stroke, options.foreground);

    if (!drawn)
      return std::unexpected(drawingError(drawn.error()));
  }

  if (ring->aromatic) {
    const double innerRadius = radius * AROMATIC_RADIUS_FRACTION;
    auto previous = portals::drawing::Point{center.x + innerRadius, center.y};

    for (std::size_t step = 1; step <= CIRCLE_SEGMENTS; ++step) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);

      const double angle = step * 2 * std::numbers::pi / CIRCLE_SEGMENTS;
      const portals::drawing::Point next{center.x + innerRadius * std::cos(angle),
                                         center.y + innerRadius * std::sin(angle)};
      auto drawn = builder->line(previous, next, stroke, options.foreground);

      if (!drawn)
        return std::unexpected(drawingError(drawn.error()));

      previous = next;
    }
  }

  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto scene = std::move(*builder).finish();

  if (!scene)
    return std::unexpected(drawingError(scene.error()));

  return Prepared{std::move(*scene), {static_cast<int>(width), static_cast<int>(height)}, 0};
}
} // namespace reader_chemistry
