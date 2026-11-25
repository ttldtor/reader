// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace reader {
namespace {
struct Piece {
  std::size_t begin;
  std::size_t end;
  Span style;
};

struct Cluster {
  std::vector<Span> spans;
  int cells;
  bool space;
  bool newline;
  bool tab;
  TextByteRange source;
};

[[noreturn]] void fail(ErrorCode code, const char *message) {
  throw ReaderError(code, message);
}

void appendSpan(std::vector<Span> &out, const Span &style, std::string_view text) {
  if (text.empty()) {
    return;
  }

  if (!out.empty() && out.back().bold == style.bold && out.back().italic == style.italic &&
      out.back().underline == style.underline && out.back().link == style.link && out.back().code == style.code &&
      out.back().authoredToken == style.authoredToken && out.back().token == style.token) {
    out.back().text.append(text);
  } else {
    out.push_back({std::string(text), style.bold, style.italic, style.underline, style.link, style.code,
                   style.authoredToken, style.token});
  }
}

void addRow(Layout &layout, Row row) {
  if (layout.rows.size() >= layout.options.maxRows) {
    fail(ErrorCode::LIMIT_EXCEEDED, "Layout row limit exceeded");
  }

  layout.rows.push_back(std::move(row));
}

// Preserve only layout separators; all other terminal controls still pass through sanitization.
std::string sanitizePreformattedText(std::string_view text) {
  std::string result;
  std::size_t begin{};

  while (begin < text.size()) {
    const auto separator = text.find_first_of("\n\t", begin);
    const auto end = separator == std::string_view::npos ? text.size() : separator;

    result += sanitizeText(text.substr(begin, end - begin));

    if (separator == std::string_view::npos)
      break;

    result += text[separator];
    begin = separator + 1;
  }

  return result;
}

std::string paragraphText(const Paragraph &paragraph, std::vector<Piece> *pieces = nullptr) {
  std::string text;

  for (const auto &span : paragraph.spans) {
    auto clean = paragraph.preformatted ? sanitizePreformattedText(span.text) : sanitizeText(span.text);
    const auto begin = text.size();

    text += clean;

    if (pieces) {
      pieces->push_back({begin, text.size(), span});
    }
  }

  return text;
}

std::vector<Cluster> clusters(const Paragraph &paragraph, portals::WidthPolicy policy) {
  std::vector<Piece> pieces;
  const auto text = paragraphText(paragraph, &pieces);

  auto measured = portals::GraphemeText::from(text, policy);

  if (!measured) {
    fail(measured.error().kind == portals::TextErrorKind::INVALID_UTF8 ? ErrorCode::INVALID_DOCUMENT
                                                                       : ErrorCode::LIMIT_EXCEEDED,
         "Cannot measure paragraph text");
  }

  std::vector<Cluster> result;
  std::size_t pieceIndex = 0;

  for (const auto &grapheme : measured->graphemes()) {
    auto bytes = measured->bytes().substr(grapheme.byte_begin, grapheme.byte_end - grapheme.byte_begin);

    Cluster cluster{
      {}, grapheme.cells, bytes == " ", bytes == "\n", bytes == "\t", {grapheme.byte_begin, grapheme.byte_end}};

    while (pieceIndex < pieces.size() && pieces[pieceIndex].end <= grapheme.byte_begin) {
      ++pieceIndex;
    }

    // A style boundary inside a grapheme cannot be painted independently.
    // Apply the first code point's style to the complete cluster.
    if (pieceIndex < pieces.size()) {
      appendSpan(cluster.spans, pieces[pieceIndex].style, bytes);
    }

    result.push_back(std::move(cluster));
  }

  return result;
}

void appendSourceRun(TextRow &row, std::size_t renderedBegin, std::size_t renderedLength, TextByteRange source) {
  if (!renderedLength) {
    return;
  }

  const TextByteRange rendered{renderedBegin, renderedBegin + renderedLength};

  if (!row.sourceRuns.empty()) {
    auto &last = row.sourceRuns.back();

    const bool linear = last.rendered.end - last.rendered.begin == last.source.end - last.source.begin;

    if (last.rendered.end == rendered.begin &&
        ((linear && renderedLength == source.end - source.begin && last.source.end == source.begin) ||
         last.source == source)) {
      last.rendered.end = rendered.end;
      last.source.end = source.end;

      return;
    }
  }

  row.sourceRuns.push_back({rendered, source});
}

struct ParagraphArea {
  int left;
  int right;
  int firstLeft;
};

ParagraphArea paragraphArea(const ParagraphGeometry &geometry, int columns) {
  for (const auto value :
       {geometry.leftInset, geometry.rightInset, geometry.firstLineIndent, geometry.spaceBefore, geometry.spaceAfter}) {
    if (!std::isfinite(value)) {
      fail(ErrorCode::INVALID_DOCUMENT, "Non-finite paragraph geometry");
    }
  }

  const auto cells = [columns](double fraction) {
    return static_cast<int>(std::llround(std::clamp(fraction, -1.0, 1.0) * columns));
  };

  auto left = std::max(0, cells(geometry.leftInset));
  auto right = std::max(0, cells(geometry.rightInset));
  // Keep room for a wide grapheme whenever the viewport itself allows one.
  const auto available = columns - std::min(2, columns);
  const auto total = static_cast<std::int64_t>(left) + right;

  if (total > available) {
    left = static_cast<int>(static_cast<std::int64_t>(left) * available / total);
    right = available - left;
  }

  const auto first = static_cast<std::int64_t>(left) + cells(geometry.firstLineIndent);

  return {left, right, static_cast<int>(std::clamp<std::int64_t>(first, 0, available - right))};
}

void paragraphSpacing(Layout &layout, std::size_t block, double requested) {
  const auto count = static_cast<int>(
    std::llround(std::clamp(requested, 0.0, static_cast<double>(layout.options.maxParagraphSpacingRows))));

  for (int index = 0; index < count; ++index) {
    addRow(layout, TextRow{block, {}, 0, false, {}, {}});
  }
}

void layoutPreformatted(Layout &layout, const Paragraph &paragraph, std::size_t block, ParagraphArea area) {
  constexpr int TAB_COLUMNS = 4;

  const auto items = clusters(paragraph, layout.options.widthPolicy);

  TextRow row{block, {}, area.firstLeft, true, {}, {}};
  int columns = layout.options.columns - area.firstLeft - area.right;
  int width{};
  int tabColumn{};
  std::size_t renderedBytes{};
  const auto emitRow = [&] {
    const auto sourceEnd = row.source.end;

    addRow(layout, std::move(row));
    row = {block, {}, area.left, true, {}, {}};
    columns = layout.options.columns - area.left - area.right;
    row.source = {sourceEnd, sourceEnd};
    width = 0;
    renderedBytes = 0;
  };

  const auto append = [&](const Span &style, std::string_view text, int cells, TextByteRange source) {
    if (cells > columns)
      fail(ErrorCode::INVALID_DOCUMENT, "Grapheme wider than layout");

    if (cells > columns - width)
      emitRow();

    appendSpan(row.spans, style, text);
    appendSourceRun(row, renderedBytes, text.size(), source);
    renderedBytes += text.size();
    row.source.begin = std::min(row.source.begin, source.begin);
    row.source.end = std::max(row.source.end, source.end);
    width += cells;
    // Tab stops belong to the authored logical line, independent of soft wrapping.
    tabColumn = (tabColumn + cells) % TAB_COLUMNS;
  };

  for (const auto &item : items) {
    if (item.newline) {
      row.source.end = item.source.end;
      emitRow();
      tabColumn = 0;

      continue;
    }

    if (item.tab) {
      const auto spaces = TAB_COLUMNS - tabColumn;

      for (int index = 0; index < spaces; ++index)
        append(item.spans.front(), " ", 1, item.source);

      continue;
    }

    for (const auto &span : item.spans)
      append(span, span.text, item.cells, item.source);
  }

  emitRow();
}

void layoutParagraph(Layout &layout, const Paragraph &paragraph, std::size_t block, ParagraphArea area) {
  auto items = clusters(paragraph, layout.options.widthPolicy);
  auto alignment = paragraph.alignment.value_or(paragraph.heading ? Alignment::CENTER : layout.options.alignment);
  std::size_t begin = 0;
  bool firstRow = true;

  do {
    const auto left = firstRow ? area.firstLeft : area.left;
    const auto columns = layout.options.columns - left - area.right;
    const auto sourceBegin = begin < items.size() ? items[begin].source.begin
                             : items.empty()      ? 0
                                                  : items.back().source.end;

    while (begin < items.size() && items[begin].space) {
      ++begin;
    }

    auto end = begin;
    auto lastSpace = items.size();

    int width = 0;
    int widthAtSpace = 0;

    while (end < items.size() && items[end].cells <= columns - width) {
      if (items[end].space) {
        lastSpace = end;
        widthAtSpace = width;
      }

      width += items[end].cells;
      ++end;
    }

    if (end == begin && begin < items.size()) {
      fail(ErrorCode::INVALID_DOCUMENT, "Grapheme wider than layout");
    }

    auto next = end;

    if (end < items.size() && !items[end].space && lastSpace != items.size()) {
      end = lastSpace;
      next = lastSpace + 1;
      width = widthAtSpace;
    }

    while (end > begin && items[end - 1].space) {
      width -= items[--end].cells;
    }

    while (next < items.size() && items[next].space) {
      ++next;
    }

    const bool lastRow = next == items.size();
    int extra = columns - width;
    int gaps = 0;

    if (alignment == Alignment::JUSTIFY && !lastRow) {
      for (auto i = begin + (begin < end); i + 1 < end; ++i) {
        if (items[i].space && !items[i - 1].space) {
          ++gaps;
        }
      }
    }

    TextRow row{block, {}, left, false, {}, {}};
    row.source = {sourceBegin, next < items.size() ? items[next].source.begin
                               : items.empty()     ? 0
                                                   : items.back().source.end};

    std::size_t renderedBytes{};

    if (alignment == Alignment::CENTER) {
      row.leading += extra / 2;
    } else if (alignment == Alignment::RIGHT) {
      row.leading += extra;
    }

    for (auto i = begin; i < end; ++i) {
      for (const auto &span : items[i].spans) {
        appendSpan(row.spans, span, span.text);
        appendSourceRun(row, renderedBytes, span.text.size(), items[i].source);
        renderedBytes += span.text.size();
      }

      if (gaps && items[i].space && i > begin && i + 1 < end && !items[i - 1].space) {
        auto count = extra / gaps;

        extra -= count;
        --gaps;

        const auto added = static_cast<std::size_t>(count);

        appendSpan(row.spans, items[i].spans.front(), std::string(added, ' '));
        appendSourceRun(row, renderedBytes, added, items[i].source);
        renderedBytes += added;
      }
    }

    addRow(layout, std::move(row));
    begin = next;
    firstRow = false;
  } while (begin < items.size());
}

void layoutImage(Layout &layout, const ImageBlock &image, std::size_t block, const ImageSizeResolver &resolver) {
  if (!resolver) {
    fail(ErrorCode::INVALID_IMAGE, "Image size resolver is missing");
  }

  auto source = resolver(image.resource);

  if (source.width <= 0 || source.height <= 0) {
    fail(ErrorCode::INVALID_IMAGE, "Invalid image dimensions");
  }

  auto available = static_cast<std::int64_t>(layout.options.columns) * layout.options.cell.width;
  auto width = std::min<std::int64_t>({source.width, available, layout.options.maxImageWidth});
  auto height = std::max<std::int64_t>(1, static_cast<std::int64_t>(source.height) * width / source.width);
  auto count = (height + layout.options.cell.height - 1) / layout.options.cell.height;

  if (static_cast<std::uint64_t>(count) > layout.options.maxRows - layout.rows.size()) {
    fail(ErrorCode::LIMIT_EXCEEDED, "Layout row limit exceeded");
  }

  PixelSize size{static_cast<int>(width), static_cast<int>(height)};

  auto cells = (width + layout.options.cell.width - 1) / layout.options.cell.width;
  auto leading = static_cast<int>((layout.options.columns - cells) / 2);

  for (std::int64_t y = 0; y < height; y += layout.options.cell.height) {
    addRow(layout, ImageRow{block, image.resource, static_cast<int>(y), size, leading});
  }
}
} // namespace

std::string sanitizeText(std::string_view text) {
  auto valid = portals::GraphemeText::from(text);

  if (!valid) {
    fail(valid.error().kind == portals::TextErrorKind::INVALID_UTF8 ? ErrorCode::INVALID_DOCUMENT
                                                                    : ErrorCode::LIMIT_EXCEEDED,
         "Invalid or oversized UTF-8 text");
  }

  std::string result;

  for (std::size_t i = 0; i < text.size();) {
    auto byte = static_cast<unsigned char>(text[i]);
    std::size_t length = byte < 0x80 ? 1 : byte < 0xE0 ? 2 : byte < 0xF0 ? 3 : 4;
    bool control = byte < 0x20 || byte == 0x7F ||
                   (byte == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) >= 0x80 &&
                    static_cast<unsigned char>(text[i + 1]) <= 0x9F);

    if (control) {
      result.push_back(' ');
    } else {
      result.append(text.substr(i, length));
    }

    i += length;
  }

  return result;
}

std::string paragraphLayoutText(const Paragraph &paragraph) {
  return paragraphText(paragraph);
}

std::vector<TextByteRange> renderedMatchRanges(const TextRow &row, std::size_t begin, std::size_t end) {
  std::vector<TextByteRange> selected;

  if (begin >= end) {
    return selected;
  }

  for (const auto &run : row.sourceRuns) {
    const auto first = std::max(begin, run.source.begin);
    const auto last = std::min(end, run.source.end);

    if (first >= last) {
      continue;
    }

    auto rendered = run.rendered;

    if (run.rendered.end - run.rendered.begin == run.source.end - run.source.begin) {
      rendered.begin += first - run.source.begin;
      rendered.end = run.rendered.begin + last - run.source.begin;
    }

    if (!selected.empty() && selected.back().end >= rendered.begin) {
      selected.back().end = std::max(selected.back().end, rendered.end);
    } else {
      selected.push_back(rendered);
    }
  }

  if (selected.empty()) {
    return selected;
  }

  std::string text;

  for (const auto &span : row.spans) {
    text += span.text;
  }

  // Expanded TAB rows can exceed the source paragraph's input cap. These
  // temporary bounds follow already-owned row bytes; segmentation is independent
  // of width policy, so the narrow policy also avoids extra display-cell growth.
  portals::TextLimits limits;
  limits.max_input_bytes = text.size();
  limits.max_cluster_bytes = text.size();
  limits.max_graphemes = text.size();
  limits.max_cells = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
  portals::WidthPolicy policy;
  policy.emoji = portals::EmojiWidth::ONE;

  auto measured = portals::GraphemeText::from(text, policy, limits);

  if (!measured) {
    fail(measured.error().kind == portals::TextErrorKind::INVALID_UTF8 ? ErrorCode::INVALID_DOCUMENT
                                                                       : ErrorCode::LIMIT_EXCEEDED,
         "Cannot measure selected row text");
  }

  std::vector<TextByteRange> result;
  std::size_t selectedIndex{};

  for (const auto &grapheme : measured->graphemes()) {
    while (selectedIndex < selected.size() && selected[selectedIndex].end <= grapheme.byte_begin) {
      ++selectedIndex;
    }

    if (selectedIndex == selected.size()) {
      break;
    }

    if (selected[selectedIndex].begin < grapheme.byte_end) {
      if (!result.empty() && result.back().end == grapheme.byte_begin) {
        result.back().end = grapheme.byte_end;
      } else {
        result.push_back({grapheme.byte_begin, grapheme.byte_end});
      }
    }
  }

  return result;
}

Layout buildLayout(const Document &document, const LayoutOptions &options, const ImageSizeResolver &imageSize) {
  if (options.columns <= 0 || options.cell.width <= 0 || options.cell.height <= 0 || options.maxImageWidth <= 0 ||
      options.maxParagraphSpacingRows < 0 || options.maxRows == 0) {
    fail(ErrorCode::INVALID_DOCUMENT, "Invalid layout geometry or row limit");
  }

  Layout layout;
  layout.options = options;

  for (std::size_t block = 0; block < document.blocks.size(); ++block) {
    layout.starts.push_back(layout.rows.size());

    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[block])) {
      const auto area = paragraphArea(paragraph->geometry, options.columns);

      paragraphSpacing(layout, block, paragraph->geometry.spaceBefore);

      if (paragraph->preformatted)
        layoutPreformatted(layout, *paragraph, block, area);
      else
        layoutParagraph(layout, *paragraph, block, area);

      paragraphSpacing(layout, block, paragraph->geometry.spaceAfter);
    } else {
      layoutImage(layout, std::get<ImageBlock>(document.blocks[block]), block, imageSize);
    }

    layout.lengths.push_back(layout.rows.size() - layout.starts.back());
  }

  return layout;
}

std::size_t Layout::rowForTextRange(std::size_t block, std::size_t begin, std::size_t end) const {
  if (rows.empty() || starts.empty()) {
    return 0;
  }

  block = std::min(block, starts.size() - 1);

  const auto first = std::min(starts[block], rows.size() - 1);
  const auto count = block < lengths.size() ? std::min(lengths[block], rows.size() - first) : 0;
  auto nearest = first;
  auto distance = std::numeric_limits<std::size_t>::max();
  std::optional<std::size_t> covering;

  for (auto index = first; index < first + count; ++index) {
    const auto *row = std::get_if<TextRow>(&rows[index]);

    if (!row) {
      continue;
    }

    if (begin < end) {
      for (const auto &run : row->sourceRuns) {
        if (begin < run.source.end && end > run.source.begin) {
          return index;
        }
      }
    }

    if (!covering && begin >= row->source.begin &&
        (begin < row->source.end || (row->source.begin == row->source.end && begin == row->source.begin))) {
      covering = index;
    }

    const auto gap = begin < row->source.begin ? row->source.begin - begin
                     : begin > row->source.end ? begin - row->source.end
                                               : 0;

    if (gap < distance) {
      nearest = index;
      distance = gap;
    }
  }

  return covering.value_or(nearest);
}

Anchor Layout::anchor(std::size_t offset) const {
  if (rows.empty()) {
    return {};
  }

  offset = std::min(offset, rows.size() - 1);

  auto it = std::upper_bound(starts.begin(), starts.end(), offset);
  auto block = static_cast<std::size_t>(it - starts.begin() - 1);
  auto length = lengths[block];

  return {block, length > 1 ? static_cast<double>(offset - starts[block]) / (length - 1) : 0.0};
}

std::size_t Layout::restore(Anchor value) const {
  if (rows.empty() || starts.empty()) {
    return 0;
  }

  auto block = std::min(value.block, starts.size() - 1);
  auto fraction = std::isfinite(value.fraction) ? std::clamp(value.fraction, 0.0, 1.0) : 0.0;

  return starts[block] + static_cast<std::size_t>(std::llround(fraction * (lengths[block] - 1)));
}
} // namespace reader
