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
constexpr double BRANCH_LABEL_GAP_EM = 0.16;
constexpr double GROUP_GLYPH_GAP_EM = 0.08;
constexpr double MIN_BRANCH_LABEL_GAP = 2;
constexpr double MIN_GROUP_GLYPH_GAP = 1.5;
constexpr double DIRECTION_EPSILON = 1e-10;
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
  RingParser(std::string_view input, std::size_t maxItems) : input_(input), maxItems_(maxItems) {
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

    if (auto branch = parseBranch(result, 0); !branch)
      return std::unexpected(branch.error());

    for (std::size_t edge = 0; edge < result.bonds.size(); ++edge) {
      auto &bond = result.bonds[edge];
      skipWhitespace();

      if (at_ == input_.size())
        return std::unexpected(Error::INVALID_INPUT);

      const char token = input_[at_++];

      if (token != '-' && token != '=')
        return std::unexpected(token == ')' ? Error::INVALID_INPUT : Error::UNSUPPORTED);

      bond = token == '=' ? BondOrder::DOUBLE : BondOrder::SINGLE;

      if (result.aromatic && bond != BondOrder::SINGLE)
        return std::unexpected(Error::UNSUPPORTED);

      if (auto branch = parseBranch(result, (edge + 1) % result.bonds.size()); !branch)
        return std::unexpected(branch.error());
    }

    if (!take(')'))
      return std::unexpected(Error::INVALID_INPUT);

    skipWhitespace();

    if (at_ != input_.size())
      return std::unexpected(Error::UNSUPPORTED);

    return result;
  }

private:
  std::expected<void, Error> parseBranch(Ring &ring, std::size_t vertex) {
    if (!take('('))
      return {};

    if (ring.hydroxyVertices[vertex])
      return std::unexpected(Error::UNSUPPORTED);

    if (maxItems_ < ring.bonds.size() + branchCount_ + 1)
      return std::unexpected(Error::LIMIT);

    if (!take('-'))
      return std::unexpected(Error::UNSUPPORTED);

    skipWhitespace();

    if (input_.substr(at_, 2) != "OH")
      return std::unexpected(Error::UNSUPPORTED);

    at_ += 2;

    if (!take(')'))
      return std::unexpected(Error::UNSUPPORTED);

    if (!ring.hydroxyVertex)
      ring.hydroxyVertex = vertex;

    ring.hydroxyVertices[vertex] = true;
    ++branchCount_;

    return {};
  }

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
  std::size_t maxItems_{};
  std::size_t at_{};
  std::size_t branchCount_{};
};

struct Branch {
  portals::drawing::Point oxygen{}, hydrogen{}, end{};
  double left{}, top{}, right{}, bottom{};
};

struct BranchLayout {
  std::array<Branch, 6> branches{};
  double left{}, top{}, right{}, bottom{};
};

bool intersectsLabel(portals::drawing::Point first, portals::drawing::Point last, const Branch &box, double margin) {
  double lower = 0, upper = 1;
  const auto clip = [&](double position, double delta, double minimum, double maximum) {
    if (std::abs(delta) < DIRECTION_EPSILON)
      return position >= minimum && position <= maximum;

    double tNear = (minimum - position) / delta, tFar = (maximum - position) / delta;

    if (tNear > tFar)
      std::swap(tNear, tFar);

    lower = std::max(lower, tNear);
    upper = std::min(upper, tFar);

    return lower <= upper;
  };

  return clip(first.x, last.x - first.x, box.left - margin, box.right + margin) &&
         clip(first.y, last.y - first.y, box.top - margin, box.bottom + margin);
}

std::optional<BranchLayout> layoutBranches(const Ring &ring, const std::array<portals::drawing::Point, 6> &points,
                                           portals::drawing::Point center, double radius, double stroke, double padding,
                                           double baseWidth, double baseHeight, double branchScale,
                                           const portals::drawing::TextMetrics &oxygenMetrics,
                                           const portals::drawing::TextMetrics &hydrogenMetrics, double fontHeight) {
  BranchLayout layout;

  layout.right = baseWidth;
  layout.bottom = baseHeight;

  const double halfWidth = (oxygenMetrics.inkRight - oxygenMetrics.inkLeft) / 2;
  const double halfHeight = (oxygenMetrics.inkBottom - oxygenMetrics.inkTop) / 2;
  const double labelGap = std::max(MIN_BRANCH_LABEL_GAP, fontHeight * BRANCH_LABEL_GAP_EM) + stroke / 2;
  const double glyphGap = std::max(MIN_GROUP_GLYPH_GAP, fontHeight * GROUP_GLYPH_GAP_EM);

  for (std::size_t i = 0; i < points.size(); ++i) {
    if (!ring.hydroxyVertices[i])
      continue;

    const auto vertex = points[i];
    const portals::drawing::Point direction{(vertex.x - center.x) / radius, (vertex.y - center.y) / radius};
    const double support = std::abs(direction.x) * halfWidth + std::abs(direction.y) * halfHeight;

    auto &branch = layout.branches[i];

    branch.end = {vertex.x + direction.x * radius * branchScale, vertex.y + direction.y * radius * branchScale};
    branch.oxygen = {
      branch.end.x + direction.x * (support + labelGap) - (oxygenMetrics.inkLeft + oxygenMetrics.inkRight) / 2,
      branch.end.y + direction.y * (support + labelGap) - (oxygenMetrics.inkTop + oxygenMetrics.inkBottom) / 2};
    branch.hydrogen.y = branch.oxygen.y;
    // Reverse the visible group on the left so the branch always approaches O.
    branch.hydrogen.x = direction.x < -DIRECTION_EPSILON
                          ? branch.oxygen.x + oxygenMetrics.inkLeft - glyphGap - hydrogenMetrics.inkRight
                          : branch.oxygen.x + oxygenMetrics.inkRight + glyphGap - hydrogenMetrics.inkLeft;

    branch.left = std::min(branch.oxygen.x + oxygenMetrics.inkLeft, branch.hydrogen.x + hydrogenMetrics.inkLeft);
    branch.top = std::min(branch.oxygen.y + oxygenMetrics.inkTop, branch.hydrogen.y + hydrogenMetrics.inkTop);
    branch.right = std::max(branch.oxygen.x + oxygenMetrics.inkRight, branch.hydrogen.x + hydrogenMetrics.inkRight);
    branch.bottom = std::max(branch.oxygen.y + oxygenMetrics.inkBottom, branch.hydrogen.y + hydrogenMetrics.inkBottom);
    layout.left = std::min(layout.left, branch.left - padding);
    layout.top = std::min(layout.top, branch.top - padding);
    layout.right = std::max(layout.right, branch.right + padding);
    layout.bottom = std::max(layout.bottom, branch.bottom + padding);
  }

  for (std::size_t i = 0; i < points.size(); ++i) {
    if (!ring.hydroxyVertices[i])
      continue;

    for (std::size_t j = 0; j < points.size(); ++j) {
      if (i == j || !ring.hydroxyVertices[j])
        continue;

      const auto &a = layout.branches[i];
      const auto &b = layout.branches[j];

      if (i < j && a.left <= b.right + stroke && b.left <= a.right + stroke && a.top <= b.bottom + stroke &&
          b.top <= a.bottom + stroke)
        return std::nullopt;

      if (intersectsLabel(points[i], a.end, b, stroke))
        return std::nullopt;
    }
  }

  return layout;
}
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

  return RingParser(input, maxItems).parse();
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
  const double baseWidth = std::ceil(std::sqrt(3.0) * radius + padding * 2);
  const double baseHeight = std::ceil(radius * 2 + padding * 2);
  portals::drawing::Point center{baseWidth / 2, baseHeight / 2};
  std::array<portals::drawing::Point, 6> points;

  for (std::size_t i = 0; i < points.size(); ++i) {
    const double angle = -std::numbers::pi / 2 + i * std::numbers::pi / 3;

    points[i] = {center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)};
  }

  const auto branchCount = std::count(ring->hydroxyVertices.begin(), ring->hydroxyVertices.end(), true);
  BranchLayout layout;

  layout.right = baseWidth;
  layout.bottom = baseHeight;

  if (branchCount > 0) {
    auto oxygenMetrics = font.measure("O", options.fontHeight);
    auto hydrogenMetrics = font.measure("H", options.fontHeight);

    if (!oxygenMetrics || !hydrogenMetrics)
      return std::unexpected(drawingError(!oxygenMetrics ? oxygenMetrics.error() : hydrogenMetrics.error()));

    // Preserve the full-length layout whenever it fits. Only multi-OH structures
    // try shorter radial bonds; ring scale, font metrics and stroke stay unchanged.
    constexpr std::array BRANCH_SCALES{1.0, 0.875, 0.75, 0.625, 0.5};
    bool found = false;

    for (const double scale : BRANCH_SCALES) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);

      if (branchCount == 1 && scale != 1.0)
        break;

      auto candidate = layoutBranches(*ring, points, center, radius, stroke, padding, baseWidth, baseHeight, scale,
                                      *oxygenMetrics, *hydrogenMetrics, options.fontHeight);

      if (!candidate)
        continue;

      const double width = std::ceil(candidate->right + std::ceil(-candidate->left));
      const double height = std::ceil(candidate->bottom + std::ceil(-candidate->top));

      if (width <= options.maxWidth && height <= options.maxHeight) {
        layout = *candidate;
        found = true;

        break;
      }
    }

    if (!found)
      return std::unexpected(Error::LIMIT);
  }

  // Integer translation preserves the original bare-ring raster phase exactly.
  const portals::drawing::Point shift{std::ceil(-layout.left), std::ceil(-layout.top)};
  const double width = std::ceil(layout.right + shift.x), height = std::ceil(layout.bottom + shift.y);

  if (width > options.maxWidth || height > options.maxHeight)
    return std::unexpected(Error::LIMIT);

  const auto translate = [&](portals::drawing::Point &point) {
    point.x += shift.x;
    point.y += shift.y;
  };

  translate(center);

  for (auto &point : points)
    translate(point);

  for (auto &branch : layout.branches) {
    translate(branch.oxygen);
    translate(branch.hydrogen);
    translate(branch.end);
  }

  portals::drawing::Limits limits;

  limits.maxCommands = points.size() * 2 + CIRCLE_SEGMENTS + branchCount * 3;
  limits.maxTextBytes = std::max<std::size_t>(1, branchCount * 2);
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

  for (std::size_t i = 0; i < points.size(); ++i) {
    if (!ring->hydroxyVertices[i])
      continue;

    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto &branch = layout.branches[i];
    auto drawn = builder->line(points[i], branch.end, stroke, options.foreground);

    if (!drawn)
      return std::unexpected(drawingError(drawn.error()));

    drawn = builder->text(font, "O", branch.oxygen, options.fontHeight, options.foreground);

    if (!drawn)
      return std::unexpected(drawingError(drawn.error()));

    drawn = builder->text(font, "H", branch.hydrogen, options.fontHeight, options.foreground);

    if (!drawn)
      return std::unexpected(drawingError(drawn.error()));
  }

  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto scene = std::move(*builder).finish();

  if (!scene)
    return std::unexpected(drawingError(scene.error()));

  return Prepared{std::move(*scene), {static_cast<int>(width), static_cast<int>(height)}, 0};
}
} // namespace reader_chemistry
