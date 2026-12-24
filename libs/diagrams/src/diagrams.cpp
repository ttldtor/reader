// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <new>
#include <reader_diagrams/reader_diagrams.hpp>
#include <utility>
#include <vector>

namespace reader_diagrams {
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

std::string_view trim(std::string_view value) {
  const auto start = value.find_first_not_of(" \t");
  if (start == std::string_view::npos)
    return {};
  return value.substr(start, value.find_last_not_of(" \t") - start + 1);
}

template <class Emit> std::expected<void, Error> scan(std::string_view input, std::size_t maxItems, Emit emit) {
  std::size_t count = 0;
  while (true) {
    const auto end = input.find("->");
    auto label = trim(input.substr(0, end));
    if (label.empty() || label.find_first_of("\r\n") != std::string_view::npos)
      return std::unexpected(Error::INVALID_INPUT);
    if (count == maxItems)
      return std::unexpected(Error::LIMIT);
    emit(label);
    ++count;
    if (end == std::string_view::npos)
      break;
    input.remove_prefix(end + 2);
  }
  if (count < 2)
    return std::unexpected(Error::INVALID_INPUT);
  return {};
}

// Mermaid's first slice is one chain, never an approximation of a graph.
// Node IDs are held as views into the caller's input and never escape scanning.
bool isIdStart(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isIdChar(char c) {
  return isIdStart(c) || (c >= '0' && c <= '9');
}

bool validUtf8(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i++]);
    if (c < 0x80) {
      if (c < 0x20 || c == 0x7f)
        return false;
      continue;
    }
    unsigned length = 0;
    std::uint32_t scalar = 0;
    if (c >= 0xc2 && c <= 0xdf) {
      length = 1;
      scalar = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
      length = 2;
      scalar = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      length = 3;
      scalar = c & 0x07;
    } else
      return false;
    if (length > text.size() - i)
      return false;
    for (unsigned j = 0; j < length; ++j) {
      const auto continuation = static_cast<unsigned char>(text[i++]);
      if ((continuation & 0xc0) != 0x80)
        return false;
      scalar = (scalar << 6) | (continuation & 0x3f);
    }
    if ((length == 2 && scalar < 0x800) || (length == 3 && scalar < 0x10000) ||
        (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff || (scalar >= 0x80 && scalar <= 0x9f))
      return false;
  }
  return true;
}

void skipSpace(std::string_view input, std::size_t &offset) {
  while (offset < input.size() &&
         (input[offset] == ' ' || input[offset] == '\t' || input[offset] == '\r' || input[offset] == '\n'))
    ++offset;
}

template <class Emit> std::expected<bool, Error> scanMermaid(std::string_view input, std::size_t maxItems, Emit emit) {
  std::size_t pos = 0;
  skipSpace(input, pos);
  const auto headerStart = pos;
  while (pos < input.size() && isIdChar(input[pos]))
    ++pos;
  const auto header = input.substr(headerStart, pos - headerStart);
  if (header != "flowchart" && header != "graph")
    return std::unexpected(Error::UNSUPPORTED);
  if (pos == input.size() || (input[pos] != ' ' && input[pos] != '\t'))
    return std::unexpected(Error::INVALID_INPUT);
  while (pos < input.size() && (input[pos] == ' ' || input[pos] == '\t'))
    ++pos;
  const auto directionStart = pos;
  while (pos < input.size() && isIdChar(input[pos]))
    ++pos;
  const auto direction = input.substr(directionStart, pos - directionStart);
  if (direction != "LR" && direction != "TB" && direction != "TD")
    return std::unexpected(Error::UNSUPPORTED);
  if (pos == input.size() || (input[pos] != '\n' && input[pos] != '\r'))
    return std::unexpected(Error::INVALID_INPUT);
  skipSpace(input, pos);
  std::array<std::string_view, 128> ids{};
  std::size_t count = 0;
  while (pos < input.size()) {
    if (count >= maxItems)
      return std::unexpected(Error::LIMIT);
    if (!isIdStart(input[pos]))
      return std::unexpected(Error::UNSUPPORTED);
    const auto start = pos++;
    while (pos < input.size() && isIdChar(input[pos]))
      ++pos;
    const auto id = input.substr(start, pos - start);
    if (id == "end")
      return std::unexpected(Error::UNSUPPORTED);
    for (std::size_t i = 0; i < count; ++i)
      if (ids[i] == id)
        return std::unexpected(Error::UNSUPPORTED);
    ids[count++] = id;
    auto label = id;
    if (pos < input.size() && input[pos] == '[') {
      ++pos;
      const bool quoted = pos < input.size() && input[pos] == '"';
      if (quoted)
        ++pos;
      const auto begin = pos;
      while (pos < input.size() && input[pos] != '\r' && input[pos] != '\n' &&
             (quoted ? input[pos] != '"' : input[pos] != ']')) {
        const char ch = input[pos];
        const auto byte = static_cast<unsigned char>(ch);
        if (ch == '\\' || ch == '&' || ch == '<' || ch == '`' || (quoted && (ch == '*' || ch == '~' || ch == '_')) ||
            (!quoted && (byte >= 128 || !(isIdChar(ch) || ch == ' ' || ch == '-' || ch == '.'))))
          return std::unexpected(Error::UNSUPPORTED);
        ++pos;
      }
      if (pos == begin || pos == input.size() || input[pos] == '\r' || input[pos] == '\n')
        return std::unexpected(Error::INVALID_INPUT);
      label = input.substr(begin, pos - begin);
      if (!validUtf8(label))
        return std::unexpected(Error::INVALID_INPUT);
      if (quoted) {
        ++pos;
        if (pos == input.size() || input[pos] != ']')
          return std::unexpected(Error::INVALID_INPUT);
      }
      ++pos;
    }
    emit(label);
    skipSpace(input, pos);
    if (pos == input.size())
      break;
    if (input.substr(pos, 3) != "-->")
      return std::unexpected(Error::UNSUPPORTED);
    pos += 3;
    skipSpace(input, pos);
    if (pos == input.size())
      return std::unexpected(Error::INVALID_INPUT);
  }
  if (count < 2)
    return std::unexpected(Error::INVALID_INPUT);
  return direction != "LR";
}

} // namespace

std::expected<void, Error> validateChain(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  if (maxInputBytes == 0 || maxItems < 2 || maxItems > 128 || input.size() > maxInputBytes)
    return std::unexpected(Error::LIMIT);
  return scan(input, maxItems, [](std::string_view) {
  });
}

namespace {
std::expected<Prepared, Error> prepare(std::string_view input, const portals::drawing::Font &font,
                                       std::shared_ptr<portals::SourceBudget> budget, Options o, std::stop_token stop,
                                       bool mermaid) {
  if (stop.stop_requested())
    return std::unexpected(Error::CANCELLED);
  if (!budget || !font.valid() || o.maxItems < 2 || o.maxItems > 128 || o.maxInputBytes == 0 ||
      input.size() > o.maxInputBytes || o.maxWidth <= 0 || o.maxHeight <= 0 || !std::isfinite(o.fontHeight) ||
      o.fontHeight < 4 || o.fontHeight > 128)
    return std::unexpected(Error::LIMIT);

  struct Item {
    std::string_view label;
    portals::drawing::TextMetrics metrics;
    double width;
  };

  auto credit = budget->reserve({.bytes = o.maxItems * (2 * sizeof(std::string_view) + sizeof(Item))});
  if (!credit)
    return std::unexpected(mapSource(credit.error()));
  try {
    std::vector<std::string_view> labels;
    labels.reserve(o.maxItems);
    bool forceVertical = false;
    if (mermaid) {
      auto scanned = scanMermaid(input, o.maxItems, [&](std::string_view label) {
        labels.push_back(label);
      });
      if (!scanned)
        return std::unexpected(scanned.error());
      forceVertical = *scanned;
    } else {
      auto scanned = scan(input, o.maxItems, [&](std::string_view label) {
        labels.push_back(label);
      });
      if (!scanned)
        return std::unexpected(scanned.error());
    }
    std::vector<Item> items;
    items.reserve(labels.size());
    constexpr double PAD = 8, GAP = 30, BORDER = 1, ARROW = 5;
    double total = PAD * 2, widest = 0, maxAbove = 0, maxBelow = 0;
    for (auto label : labels) {
      auto metrics = font.measure(label, o.fontHeight);
      if (!metrics)
        return std::unexpected(mapDrawing(metrics.error()));
      const double w = std::max(metrics->advance, metrics->inkRight) - std::min(0.0, metrics->inkLeft) + PAD * 2;
      maxAbove = std::max(maxAbove, -metrics->inkTop);
      maxBelow = std::max(maxBelow, metrics->inkBottom);
      items.push_back({label, *metrics, w});
      total += w;
      widest = std::max(widest, w);
    }
    total += GAP * (items.size() - 1);
    const bool vertical = forceVertical || total > o.maxWidth;
    const double nodeHeight = std::ceil(std::max(o.fontHeight, maxAbove + maxBelow) + PAD * 2);
    const double width = vertical ? widest + PAD * 2 : total;
    const double height =
      vertical ? PAD * 2 + nodeHeight * items.size() + GAP * (items.size() - 1) : PAD * 2 + nodeHeight;
    if (width > o.maxWidth || height > o.maxHeight)
      return std::unexpected(Error::LIMIT);
    constexpr std::size_t COMMANDS_PER_NODE = 6;
    portals::drawing::Limits limits;
    limits.maxCommands = o.maxItems * COMMANDS_PER_NODE;
    auto builder = portals::drawing::Builder::create(budget, limits);
    if (!builder)
      return std::unexpected(mapDrawing(builder.error()));
    double x = PAD, y = PAD;
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (stop.stop_requested())
        return std::unexpected(Error::CANCELLED);
      const auto &item = items[i];
      const double w = vertical ? widest : item.width;
      const auto &metrics = item.metrics;
      const double inkWidth = metrics.inkRight - metrics.inkLeft;
      const double inkHeight = metrics.inkBottom - metrics.inkTop;

      // Advances still size the node. Center visible ink so side bearings,
      // padded labels and different ascenders/descenders cannot bias placement.
      const portals::drawing::Point textOrigin{x + (w - inkWidth) / 2 - metrics.inkLeft,
                                               y + (nodeHeight - inkHeight) / 2 - metrics.inkTop};

      if (!builder->rectangle({x, y}, w, nodeHeight, o.foreground) ||
          !builder->rectangle({x + BORDER, y + BORDER}, w - BORDER * 2, nodeHeight - BORDER * 2, o.fill) ||
          !builder->text(font, item.label, textOrigin, o.fontHeight, o.foreground))
        return std::unexpected(Error::DRAWING_FAILURE);
      if (i + 1 < items.size()) {
        if (vertical) {
          const double mid = x + w / 2, end = y + nodeHeight + GAP;
          if (!builder->line({mid, y + nodeHeight}, {mid, end}, BORDER, o.foreground) ||
              !builder->line({mid - ARROW, end - ARROW}, {mid, end}, BORDER, o.foreground) ||
              !builder->line({mid + ARROW, end - ARROW}, {mid, end}, BORDER, o.foreground))
            return std::unexpected(Error::DRAWING_FAILURE);
          y = end;
        } else {
          const double mid = y + nodeHeight / 2, end = x + w + GAP;
          if (!builder->line({x + w, mid}, {end, mid}, BORDER, o.foreground) ||
              !builder->line({end - ARROW, mid - ARROW}, {end, mid}, BORDER, o.foreground) ||
              !builder->line({end - ARROW, mid + ARROW}, {end, mid}, BORDER, o.foreground))
            return std::unexpected(Error::DRAWING_FAILURE);
          x = end;
        }
      }
    }
    auto scene = std::move(*builder).finish();
    if (!scene)
      return std::unexpected(mapDrawing(scene.error()));
    return Prepared{std::move(*scene), {static_cast<int>(std::ceil(width)), static_cast<int>(std::ceil(height))}, 0};
  } catch (const std::bad_alloc &) {
    return std::unexpected(Error::NO_MEMORY);
  }
}
} // namespace

std::expected<void, Error> validateMermaid(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems) {
  if (maxInputBytes == 0 || maxItems < 2 || maxItems > 128 || input.size() > maxInputBytes)
    return std::unexpected(Error::LIMIT);
  auto result = scanMermaid(input, maxItems, [](std::string_view) {
  });
  if (!result)
    return std::unexpected(result.error());
  return {};
}

std::expected<Prepared, Error> prepareChain(std::string_view input, const portals::drawing::Font &font,
                                            std::shared_ptr<portals::SourceBudget> budget, Options options,
                                            std::stop_token stop) {
  return prepare(input, font, std::move(budget), options, stop, false);
}

std::expected<Prepared, Error> prepareMermaid(std::string_view input, const portals::drawing::Font &font,
                                              std::shared_ptr<portals::SourceBudget> budget, Options options,
                                              std::stop_token stop) {
  return prepare(input, font, std::move(budget), options, stop, true);
}
} // namespace reader_diagrams
