// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <cmath>
#include <reader_math/reader_math.hpp>
#include <vector>

namespace reader_math {
namespace {
Error mapSource(portals::SourceError error) {
  if (error == portals::SourceError::WOULD_BLOCK)
    return Error::WOULD_BLOCK;
  if (error == portals::SourceError::NO_MEMORY)
    return Error::NO_MEMORY;
  return Error::LIMIT;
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
  if (error == E::UNSUPPORTED_GLYPH)
    return Error::UNSUPPORTED;
  return Error::DRAWING_FAILURE;
}

struct Token {
  std::string_view value;
  bool script;
};

template <class Emit> std::expected<void, Error> scan(std::string_view input, std::size_t maxItems, Emit emit) {
  std::size_t count = 0;
  for (std::size_t i = 0; i < input.size();) {
    if (count == maxItems)
      return std::unexpected(Error::LIMIT);
    const bool script = input[i] == '^';
    if (script && (count == 0 || ++i == input.size()))
      return std::unexpected(Error::INVALID_INPUT);
    auto begin = i;
    if (script && input[i] == '{') {
      begin = ++i;
      while (i < input.size() && input[i] != '}') {
        const auto c = static_cast<unsigned char>(input[i++]);
        if (c == 92)
          return std::unexpected(Error::UNSUPPORTED);
        if (c < 32 || c > 126 || c == '{' || c == '^')
          return std::unexpected(Error::INVALID_INPUT);
      }
      if (i == input.size() || i == begin)
        return std::unexpected(Error::INVALID_INPUT);
      emit(Token{input.substr(begin, i - begin), true});
      ++i;
    } else {
      const auto c = static_cast<unsigned char>(input[i++]);
      if (c == 92)
        return std::unexpected(Error::UNSUPPORTED);
      if (c < 32 || c > 126 || c == '{' || c == '}' || c == '^')
        return std::unexpected(Error::INVALID_INPUT);
      emit(Token{input.substr(begin, 1), script});
    }
    ++count;
  }
  if (count == 0)
    return std::unexpected(Error::INVALID_INPUT);
  return {};
}

std::expected<std::vector<Token>, Error> parse(std::string_view input, std::size_t maxItems) {
  std::vector<Token> result;
  result.reserve(maxItems);
  auto scanned = scan(input, maxItems, [&](Token token) {
    result.push_back(token);
  });
  if (!scanned)
    return std::unexpected(scanned.error());
  return result;
}
} // namespace

std::expected<void, Error> validateFormula(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  if (maxInputBytes == 0 || maxItems == 0 || maxItems > 4096 || input.size() > maxInputBytes)
    return std::unexpected(Error::LIMIT);
  return scan(input, maxItems, [](Token) {
  });
}

std::expected<Prepared, Error> prepareFormula(std::string_view input, const portals::drawing::Font &font,
                                              std::shared_ptr<portals::SourceBudget> budget, Options o,
                                              std::stop_token stop) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);
  if (!budget || !font.valid() || o.maxItems == 0 || o.maxItems > 4096 || o.maxInputBytes == 0 ||
      input.size() > o.maxInputBytes || o.maxWidth <= 0 || o.maxHeight <= 0 || !std::isfinite(o.fontHeight) ||
      o.fontHeight < 4 || o.fontHeight > 128)
    return std::unexpected(Error::LIMIT);
  auto credit = budget->reserve({.bytes = o.maxItems * (sizeof(Token) + sizeof(portals::drawing::TextMetrics))});
  if (!credit)
    return std::unexpected(mapSource(credit.error()));
  try {
    auto tokens = parse(input, o.maxItems);
    if (!tokens)
      return std::unexpected(tokens.error());
    auto builder = portals::drawing::Builder::create(budget);
    if (!builder)
      return std::unexpected(mapDrawing(builder.error()));
    constexpr double PADDING = 4, SCRIPT_SCALE = 0.65, SCRIPT_RISE = 0.48;
    std::vector<portals::drawing::TextMetrics> metrics;
    metrics.reserve(tokens->size());
    double x = 0, left = 0, top = 0, right = 0, bottom = 0;
    for (const auto &token : *tokens) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);
      const double size = o.fontHeight * (token.script ? SCRIPT_SCALE : 1.0);
      const double y = token.script ? -o.fontHeight * SCRIPT_RISE : 0.0;
      auto m = font.measure(token.value, size);
      if (!m)
        return std::unexpected(mapDrawing(m.error()));
      metrics.push_back(*m);
      left = std::min(left, x + m->inkLeft);
      right = std::max(right, x + m->inkRight);
      top = std::min(top, y + m->inkTop);
      bottom = std::max(bottom, y + m->inkBottom);
      x += m->advance;
    }
    right = std::max(right, x);
    const double width = std::ceil(right - left + PADDING * 2);
    const double height = std::ceil(bottom - top + PADDING * 2);
    if (width > o.maxWidth || height > o.maxHeight)
      return std::unexpected(Error::LIMIT);
    const double baseline = PADDING - top;
    x = PADDING - left;
    for (std::size_t i = 0; i < tokens->size(); ++i) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);
      const auto &token = (*tokens)[i];
      const double size = o.fontHeight * (token.script ? SCRIPT_SCALE : 1.0);
      const double y = baseline - (token.script ? o.fontHeight * SCRIPT_RISE : 0.0);
      if (token.value != " " && !builder->text(font, token.value, {x, y}, size, o.foreground))
        return std::unexpected(Error::DRAWING_FAILURE);
      x += metrics[i].advance;
    }
    auto scene = std::move(*builder).finish();
    if (!scene)
      return std::unexpected(mapDrawing(scene.error()));
    return Prepared{std::move(*scene), {static_cast<int>(width), static_cast<int>(height)}, baseline};
  } catch (const std::bad_alloc &) {
    return std::unexpected(Error::NO_MEMORY);
  }
}
} // namespace reader_math
