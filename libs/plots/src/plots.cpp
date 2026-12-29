// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <reader_plots/reader_plots.hpp>
#include <string>

#if defined(__APPLE__) && defined(_LIBCPP_VERSION)
#  include <portals/detail/floating_parse.hpp>
#endif

namespace reader_plots {
namespace {
constexpr std::size_t MAX_PLOT_INPUT_BYTES = 4096, MAX_POINTS = 4096, MAX_LABEL = 512, MAX_TICKS = 9;
constexpr std::size_t FUNCTION_SAMPLES = 513;
constexpr double DOMAIN_LIMIT = 1000, PADDING = 8;

std::from_chars_result parseDomainNumber(const char *first, const char *last, double &value) noexcept {
#if defined(__APPLE__) && defined(_LIBCPP_VERSION)
  return portals::detail::parseFloatingPoint(first, last, value);
#else
  return std::from_chars(first, last, value);
#endif
}

Error mapSource(portals::SourceError error) {
  if (error == portals::SourceError::WOULD_BLOCK)
    return Error::WOULD_BLOCK;

  return error == portals::SourceError::NO_MEMORY ? Error::NO_MEMORY : Error::LIMIT;
}

Error mapDrawing(portals::drawing::Error error) {
  using E = portals::drawing::Error;

  if (error == E::WOULD_BLOCK)
    return Error::WOULD_BLOCK;

  if (error == E::ALLOCATION_FAILURE)
    return Error::NO_MEMORY;

  if (error == E::CANCELLED)
    return Error::CANCELLED;

  if (error == E::RESOURCE_LIMIT)
    return Error::LIMIT;

  return Error::DRAWING_FAILURE;
}

bool validFunction(const FunctionPlot &p) {
  return std::isfinite(p.xMin) && std::isfinite(p.xMax) && p.xMin < p.xMax && std::abs(p.xMin) <= DOMAIN_LIMIT &&
         std::abs(p.xMax) <= DOMAIN_LIMIT &&
         (p.function == Function::RECIPROCAL_QUADRATIC || p.function == Function::SINE ||
          (p.function == Function::EXPRESSION && p.expression.valid()));
}

bool validOptions(const Options &o) {
  return o.maxPoints >= 2 && o.maxPoints <= MAX_POINTS && o.maxWidth >= 160 && o.maxWidth <= 1200 &&
         o.maxHeight >= 180 && o.maxHeight <= 800 && std::isfinite(o.fontHeight) && o.fontHeight >= 8 &&
         o.fontHeight <= 48 && o.title.size() <= MAX_LABEL && o.caption.size() <= MAX_LABEL &&
         o.annotation.size() <= MAX_LABEL && o.headerHeight >= 0 && o.headerHeight <= o.maxHeight;
}

struct Tick {
  double value{};
  std::array<char, 32> text{};
  std::size_t size{};
};

struct Ticks {
  std::array<Tick, MAX_TICKS> items;
  std::size_t size{};
};

std::expected<Ticks, Error> ticks(double lo, double hi) {
  Ticks result;
  const double raw = (hi - lo) / 5;
  const double unit = std::pow(10.0, std::floor(std::log10(raw)));

  if (!std::isfinite(unit) || unit <= 0)
    return std::unexpected(Error::INVALID_INPUT);

  const double fraction = raw / unit;
  const double step = (fraction < 1.5 ? 1 : fraction < 3 ? 2 : fraction < 7 ? 5 : 10) * unit;
  const double start = std::ceil(lo / step) * step;

  if (!std::isfinite(step) || step <= 0 || !std::isfinite(start))
    return std::unexpected(Error::INVALID_INPUT);

  for (std::size_t i = 0; i < MAX_TICKS; ++i) {
    double value = start + static_cast<double>(i) * step;

    if (!std::isfinite(value) || value > hi + step * 1e-10)
      break;

    if (value < lo)
      continue;

    if (std::abs(value) < step * 1e-10)
      value = 0;

    auto &tick = result.items[result.size];
    tick.value = value;
    auto converted =
      std::to_chars(tick.text.data(), tick.text.data() + tick.text.size(), value, std::chars_format::general, 4);

    if (converted.ec != std::errc{})
      return std::unexpected(Error::LIMIT);

    tick.size = static_cast<std::size_t>(converted.ptr - tick.text.data());
    ++result.size;
  }

  return result;
}
} // namespace

std::expected<FunctionPlot, Error> parsePlot(std::string_view input, std::size_t maxInputBytes) {
  if (maxInputBytes == 0 || maxInputBytes > MAX_PLOT_INPUT_BYTES || input.size() > maxInputBytes)
    return std::unexpected(Error::LIMIT);

  std::array<char, MAX_PLOT_INPUT_BYTES> compact{};
  FunctionPlot plot;
  bool function = false, domain = false;

  while (!input.empty()) {
    const auto end = input.find('\n');
    const auto line = input.substr(0, end);
    std::size_t size = 0;

    for (unsigned char c : line) {
      if (c == ' ' || c == '\t' || c == '\r')
        continue;

      if (c < 33 || c > 126)
        return std::unexpected(Error::INVALID_INPUT);

      compact[size++] = static_cast<char>(c);
    }

    const std::string_view value(compact.data(), size);

    if (!value.empty()) {
      if (value.starts_with("y=")) {
        if (function)
          return std::unexpected(Error::INVALID_INPUT);

        function = true;
        auto expression = reader_expression::compile(line.substr(line.find('=') + 1));

        if (!expression) {
          switch (expression.error()) {
          case reader_expression::Error::LIMIT:
            return std::unexpected(Error::LIMIT);
          case reader_expression::Error::UNSUPPORTED:
            return std::unexpected(Error::UNSUPPORTED);
          case reader_expression::Error::INVALID_INPUT:
            return std::unexpected(Error::INVALID_INPUT);
          }
        }

        if (value == "y=sin(x)") {
          plot.function = Function::SINE;
        } else if (value == "y=1/(1+x^2)") {
          plot.function = Function::RECIPROCAL_QUADRATIC;
        } else {
          plot.function = Function::EXPRESSION;
          plot.expression = std::move(*expression);
        }
      } else if (value.starts_with("x=")) {
        if (domain)
          return std::unexpected(Error::INVALID_INPUT);

        domain = true;
        const auto comma = value.find(',');

        if (comma == std::string_view::npos)
          return std::unexpected(Error::INVALID_INPUT);

        auto left = parseDomainNumber(value.data() + 2, value.data() + comma, plot.xMin);
        auto right = parseDomainNumber(value.data() + comma + 1, value.data() + value.size(), plot.xMax);

        if (left.ec != std::errc{} || right.ec != std::errc{} || left.ptr != value.data() + comma ||
            right.ptr != value.data() + value.size() || !std::isfinite(plot.xMin) || !std::isfinite(plot.xMax) ||
            plot.xMin >= plot.xMax || std::abs(plot.xMin) > DOMAIN_LIMIT || std::abs(plot.xMax) > DOMAIN_LIMIT)
          return std::unexpected(Error::INVALID_INPUT);
      } else {
        return std::unexpected(Error::UNSUPPORTED);
      }
    }

    if (end == std::string_view::npos)
      break;

    input.remove_prefix(end + 1);
  }

  if (!function)
    return std::unexpected(Error::INVALID_INPUT);

  return plot;
}

std::expected<Prepared, Error> preparePlot(std::span<const Point> points, Bounds bounds,
                                           const portals::drawing::Font &font,
                                           std::shared_ptr<portals::SourceBudget> budget, Options o,
                                           std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  const double xSpan = bounds.xMax - bounds.xMin, ySpan = bounds.yMax - bounds.yMin;

  if (!budget || !font.valid() || !validOptions(o) || points.size() < 2 || points.size() > o.maxPoints)
    return std::unexpected(Error::LIMIT);

  if (!std::isfinite(bounds.xMin) || !std::isfinite(bounds.xMax) || !std::isfinite(bounds.yMin) ||
      !std::isfinite(bounds.yMax) || !std::isfinite(xSpan) || !std::isfinite(ySpan) || xSpan <= 0 || ySpan <= 0 ||
      (o.shade && (bounds.yMin > 0 || bounds.yMax < 0)))
    return std::unexpected(Error::INVALID_INPUT);

  for (std::size_t i = 0; i < points.size(); ++i) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const auto p = points[i];

    if (!std::isfinite(p.x) || !std::isfinite(p.y) || p.x < bounds.xMin || p.x > bounds.xMax || p.y < bounds.yMin ||
        p.y > bounds.yMax || (i && p.x <= points[i - 1].x))
      return std::unexpected(Error::INVALID_INPUT);
  }

  auto scratch = budget->reserve({.bytes = sizeof(Ticks) * 2});

  if (!scratch)
    return std::unexpected(mapSource(scratch.error()));

  auto xt = ticks(bounds.xMin, bounds.xMax), yt = ticks(bounds.yMin, bounds.yMax);

  if (!xt || !yt)
    return std::unexpected(!xt ? xt.error() : yt.error());

  double widest = 0;

  for (std::size_t i = 0; i < yt->size; ++i) {
    const auto &tick = yt->items[i];
    auto measured = font.measure({tick.text.data(), tick.size}, o.fontHeight);

    if (!measured)
      return std::unexpected(mapDrawing(measured.error()));

    widest = std::max(widest, measured->advance);
  }

  const int width = o.maxWidth;
  // A composed title may be taller than the plain-label band. Preserve the
  // drawable area while staying inside the caller's existing height limit.
  const int extraHeader = std::max(0, o.headerHeight - static_cast<int>(std::ceil(o.fontHeight * 2.5)));
  const int height = std::min(o.maxHeight, static_cast<int>(std::lround(width * 0.42 + 120)) + extraHeader);
  const double left = PADDING + widest + o.fontHeight * 0.5, right = width - PADDING - o.fontHeight * 1.1;
  const double top = PADDING + std::max(o.fontHeight * 2.5, static_cast<double>(o.headerHeight));
  const double bottom = height - PADDING - o.fontHeight * 4;

  if (right - left < o.fontHeight * 4 || bottom - top < o.fontHeight * 3)
    return std::unexpected(Error::LIMIT);

  auto project = [&](Point p) {
    return portals::drawing::Point{left + (p.x - bounds.xMin) / xSpan * (right - left),
                                   bottom - (p.y - bounds.yMin) / ySpan * (bottom - top)};
  };
  const double zero = project({bounds.xMin, std::clamp(0.0, bounds.yMin, bounds.yMax)}).y;
  const double vertical = project({std::clamp(0.0, bounds.xMin, bounds.xMax), bounds.yMin}).x;
  portals::drawing::Limits limits;
  // Admit the required finite command capacity for THIS plot. Other renderers'
  // limits are untouched; total points/pixel columns remain independently capped.
  limits.maxCommands = static_cast<std::size_t>(width) + points.size() + MAX_TICKS * 6 + 24;
  limits.maxTextBytes = o.title.size() + o.caption.size() + o.annotation.size() + MAX_TICKS * 2 * 32 + 16;
  auto builder = portals::drawing::Builder::create(budget, limits);

  if (!builder)
    return std::unexpected(mapDrawing(builder.error()));

  auto line = [&](portals::drawing::Point a, portals::drawing::Point b, double stroke,
                  portals::drawing::Color color) -> std::expected<void, Error> {
    if (a.x == b.x && a.y == b.y)
      return {};

    auto result = builder->line(a, b, stroke, color);

    if (!result)
      return std::unexpected(mapDrawing(result.error()));

    return {};
  };
  auto text = [&](std::string_view value, double x, double baseline) -> std::expected<void, Error> {
    if (value.empty())
      return {};

    auto measured = font.measure(value, o.fontHeight);

    if (!measured)
      return std::unexpected(mapDrawing(measured.error()));

    if (x + measured->inkLeft < 0 || x + measured->inkRight > width || baseline + measured->inkTop < 0 ||
        baseline + measured->inkBottom > height)
      return std::unexpected(Error::LIMIT);

    auto drawn = builder->text(font, value, {x, baseline}, o.fontHeight, o.foreground);

    if (!drawn)
      return std::unexpected(mapDrawing(drawn.error()));

    return {};
  };

  if (o.shade) {
    std::size_t segment = 1;

    for (int column = 0; column < static_cast<int>(std::ceil(right - left)); ++column) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);

      const double columnLeft = left + column;
      const double stripWidth = std::min(1.0, right - columnLeft);
      const double x = bounds.xMin + (columnLeft + stripWidth / 2 - left) / (right - left) * xSpan;

      if (x < points.front().x || x > points.back().x)
        continue;

      while (segment + 1 < points.size() && points[segment].x < x)
        ++segment;

      const auto a = points[segment - 1], b = points[segment];

      if (b.breakBefore)
        continue;

      const double t = (x - a.x) / (b.x - a.x);
      const double y = std::lerp(a.y, b.y, t);
      const double screenY = project({x, y}).y;
      const double fillHeight = std::abs(screenY - zero);

      if (fillHeight <= 0)
        continue;

      auto rectangle = builder->rectangle({columnLeft, std::min(screenY, zero)}, stripWidth, fillHeight, o.fill);

      if (!rectangle)
        return std::unexpected(mapDrawing(rectangle.error()));
    }
  }

  for (std::size_t i = 0; i < xt->size; ++i) {
    const auto &tick = xt->items[i];
    const double x = project({tick.value, bounds.yMin}).x;
    const std::string_view label(tick.text.data(), tick.size);
    auto m = font.measure(label, o.fontHeight);

    if (!m)
      return std::unexpected(mapDrawing(m.error()));

    auto grid = line({x, top}, {x, bottom}, 1, o.grid);
    auto labelResult = text(label, x - m->advance / 2, bottom + o.fontHeight * 1.2);

    if (!grid || !labelResult)
      return std::unexpected(!grid ? grid.error() : labelResult.error());
  }

  for (std::size_t i = 0; i < yt->size; ++i) {
    const auto &tick = yt->items[i];
    const double y = project({bounds.xMin, tick.value}).y;
    const std::string_view label(tick.text.data(), tick.size);
    auto m = font.measure(label, o.fontHeight);

    if (!m)
      return std::unexpected(mapDrawing(m.error()));

    auto grid = line({left, y}, {right, y}, 1, o.grid);
    auto labelResult = text(label, left - o.fontHeight * 0.5 - m->advance, y - (m->inkTop + m->inkBottom) / 2);

    if (!grid || !labelResult)
      return std::unexpected(!grid ? grid.error() : labelResult.error());
  }

  for (std::size_t i = 1; i < points.size(); ++i) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    if (points[i].breakBefore)
      continue;

    auto result = line(project(points[i - 1]), project(points[i]), std::max(1.5, o.fontHeight * 0.12), o.curve);

    if (!result)
      return std::unexpected(result.error());
  }

  for (const auto &edge : std::array<std::array<portals::drawing::Point, 2>, 2>{
         {{{{left, zero}, {right, zero}}}, {{{vertical, bottom}, {vertical, top}}}}}) {
    auto result = line(edge[0], edge[1], 1.25, o.foreground);

    if (!result)
      return std::unexpected(result.error());
  }

  for (auto result : {text(o.showTitle ? o.title : std::string_view{}, PADDING, PADDING + o.fontHeight),
                      text("x", right + o.fontHeight * 0.35, zero - o.fontHeight * 0.25),
                      text("y", vertical + o.fontHeight * 0.35, top - o.fontHeight * 0.25),
                      text(o.caption, PADDING, bottom + o.fontHeight * 2.6),
                      text(o.annotation, PADDING, bottom + o.fontHeight * 3.8)}) {
    if (!result)
      return std::unexpected(result.error());
  }

  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  auto scene = std::move(*builder).finish();

  if (!scene)
    return std::unexpected(mapDrawing(scene.error()));

  return Prepared{std::move(*scene), {width, height}};
}

std::expected<Prepared, Error> prepareFunctionPlot(FunctionPlot plot, const portals::drawing::Font &font,
                                                   std::shared_ptr<portals::SourceBudget> budget, Options o,
                                                   std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);

  if (!validFunction(plot))
    return std::unexpected(Error::INVALID_INPUT);

  if (!budget || !font.valid() || !validOptions(o))
    return std::unexpected(Error::LIMIT);

  auto credit = budget->reserve({.bytes = sizeof(Point) * FUNCTION_SAMPLES});

  if (!credit)
    return std::unexpected(mapSource(credit.error()));

  std::array<Point, FUNCTION_SAMPLES> samples{};
  const auto capacity = std::min(FUNCTION_SAMPLES, o.maxPoints);
  auto count = std::min(capacity, static_cast<std::size_t>(o.maxWidth / 2 + 1));

  if (plot.function == Function::SINE) {
    constexpr double SAMPLES_PER_RADIAN = 8;
    const auto required = static_cast<std::size_t>(std::ceil((plot.xMax - plot.xMin) * SAMPLES_PER_RADIAN)) + 1;

    if (required > capacity)
      return std::unexpected(Error::LIMIT);

    count = std::max(count, required);
  }

  std::size_t written = 0, connectedSegments = 0;
  bool gap = true;
  double yMin = 0, yMax = 0, sampledArea = 0;
  bool hadGap = false;

  for (std::size_t i = 0; i < count; ++i) {
    if (stop.stop_requested())
      return std::unexpected(Error::CANCELLED);

    const double x =
      i + 1 == count ? plot.xMax : plot.xMin + (plot.xMax - plot.xMin) * static_cast<double>(i) / (count - 1);
    const auto y = plot.function == Function::EXPRESSION
                     ? plot.expression.evaluate(x)
                     : std::optional<double>{plot.function == Function::SINE ? std::sin(x) : 1 / (1 + x * x)};

    if (!y) {
      gap = true;
      hadGap = true;
      continue;
    }

    const bool connected =
      written != 0 && !gap &&
      (plot.function != Function::EXPRESSION || plot.expression.continuous(samples[written - 1].x, x));

    if (written != 0 && !connected)
      hadGap = true;

    if (connected) {
      ++connectedSegments;

      const auto previous = samples[written - 1];
      sampledArea += (previous.y * 0.5 + *y * 0.5) * (x - previous.x);

      if (!std::isfinite(sampledArea))
        return std::unexpected(Error::LIMIT);
    }

    samples[written++] = {x, *y, !connected};
    yMin = std::min(yMin, *y);
    yMax = std::max(yMax, *y);
    gap = false;
  }

  if (written < 2 || connectedSegments == 0)
    return std::unexpected(Error::UNSUPPORTED);

  std::array<char, 64> caption{};
  const std::string_view prefix = plot.function == Function::EXPRESSION
                                    ? (hadGap ? "Pieces area ~ " : "Sampled area ~ ")
                                  : plot.function == Function::SINE ? "Signed area ~ "
                                                                    : "Visible area ~ ";
  std::copy(prefix.begin(), prefix.end(), caption.begin());
  const double area = plot.function == Function::EXPRESSION ? sampledArea
                      : plot.function == Function::SINE     ? std::cos(plot.xMin) - std::cos(plot.xMax)
                                                            : std::atan(plot.xMax) - std::atan(plot.xMin);
  auto number =
    std::to_chars(caption.data() + prefix.size(), caption.data() + caption.size(), area, std::chars_format::general, 5);

  if (number.ec != std::errc{})
    return std::unexpected(Error::LIMIT);

  if (o.title.empty() && o.showTitle)
    o.title = plot.function == Function::EXPRESSION ? plot.expression.source()
              : plot.function == Function::SINE     ? "y = sin(x)"
                                                    : "y = 1 / (1 + x^2)";

  if (o.caption.empty())
    o.caption = {caption.data(), static_cast<std::size_t>(number.ptr - caption.data())};

  if (o.annotation.empty())
    o.annotation = plot.function == Function::RECIPROCAL_QUADRATIC ? "Whole real line: \xCF\x80"
                   : hadGap                                        ? "Unproven spans omitted"
                                                                   : "Fill relative to y=0";

  Bounds bounds{plot.xMin, plot.xMax, plot.function == Function::SINE ? -1.1 : 0, 1.1};
  if (plot.function == Function::EXPRESSION) {
    const double span = yMax - yMin;
    const double padding = span > 0 ? span * 0.05 : 1;
    bounds.yMin = yMin - padding;
    bounds.yMax = yMax + padding;
  }
  return preparePlot(std::span<const Point>{samples.data(), written}, bounds, font, std::move(budget), o, stop);
}
} // namespace reader_plots
