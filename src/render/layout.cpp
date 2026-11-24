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
};

[[noreturn]] void fail(ErrorCode code, const char *message) { throw ReaderError(code, message); }

void appendSpan(std::vector<Span> &out, const Span &style, std::string_view text) {
  if (text.empty()) {
    return;
  }

  if (!out.empty() && out.back().bold == style.bold && out.back().italic == style.italic &&
      out.back().underline == style.underline && out.back().link == style.link &&
      out.back().code == style.code && out.back().authoredToken == style.authoredToken &&
      out.back().token == style.token) {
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

std::vector<Cluster> clusters(const Paragraph &paragraph, portals::WidthPolicy policy) {
  std::string text;
  std::vector<Piece> pieces;

  for (const auto &span : paragraph.spans) {
    auto clean = paragraph.preformatted ? sanitizePreformattedText(span.text) : sanitizeText(span.text);
    auto begin = text.size();
    text += clean;
    pieces.push_back({begin, text.size(), span});
  }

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
    Cluster cluster{{}, grapheme.cells, bytes == " ", bytes == "\n", bytes == "\t"};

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

void layoutPreformatted(Layout &layout, const Paragraph &paragraph, std::size_t block) {
  constexpr int TAB_COLUMNS = 4;
  const auto items = clusters(paragraph, layout.options.widthPolicy);
  TextRow row{block, {}, 0, true};
  int width{};
  int tabColumn{};
  const auto emitRow = [&] {
    addRow(layout, std::move(row));
    row = {block, {}, 0, true};
    width = 0;
  };
  const auto append = [&](const Span &style, std::string_view text, int cells) {
    if (cells > layout.options.columns)
      fail(ErrorCode::INVALID_DOCUMENT, "Grapheme wider than layout");

    if (cells > layout.options.columns - width)
      emitRow();

    appendSpan(row.spans, style, text);
    width += cells;
    // Tab stops belong to the authored logical line, independent of soft wrapping.
    tabColumn = (tabColumn + cells) % TAB_COLUMNS;
  };

  for (const auto &item : items) {
    if (item.newline) {
      emitRow();
      tabColumn = 0;

      continue;
    }

    if (item.tab) {
      const auto spaces = TAB_COLUMNS - tabColumn;

      for (int index = 0; index < spaces; ++index)
        append(item.spans.front(), " ", 1);

      continue;
    }

    for (const auto &span : item.spans)
      append(span, span.text, item.cells);
  }

  emitRow();
}

void layoutParagraph(Layout &layout, const Paragraph &paragraph, std::size_t block) {
  auto items = clusters(paragraph, layout.options.widthPolicy);
  auto alignment =
    paragraph.alignment.value_or(paragraph.heading ? Alignment::CENTER : layout.options.alignment);
  std::size_t begin = 0;

  do {
    while (begin < items.size() && items[begin].space) {
      ++begin;
    }

    auto end = begin;
    auto lastSpace = items.size();
    int width = 0;
    int widthAtSpace = 0;

    while (end < items.size() && items[end].cells <= layout.options.columns - width) {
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
    int extra = layout.options.columns - width;
    int gaps = 0;

    if (alignment == Alignment::JUSTIFY && !lastRow) {
      for (auto i = begin + (begin < end); i + 1 < end; ++i) {
        if (items[i].space && !items[i - 1].space) {
          ++gaps;
        }
      }
    }

    TextRow row{block, {}, 0};

    if (alignment == Alignment::CENTER) {
      row.leading = extra / 2;
    } else if (alignment == Alignment::RIGHT) {
      row.leading = extra;
    }

    for (auto i = begin; i < end; ++i) {
      for (const auto &span : items[i].spans) {
        appendSpan(row.spans, span, span.text);
      }

      if (gaps && items[i].space && i > begin && i + 1 < end && !items[i - 1].space) {
        auto count = extra / gaps;
        extra -= count;
        --gaps;
        appendSpan(row.spans, items[i].spans.front(), std::string(static_cast<std::size_t>(count), ' '));
      }
    }

    addRow(layout, std::move(row));
    begin = next;
  } while (begin < items.size());
}

void layoutImage(Layout &layout, const ImageBlock &image, std::size_t block,
                 const ImageSizeResolver &resolver) {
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

Layout buildLayout(const Document &document, const LayoutOptions &options,
                   const ImageSizeResolver &imageSize) {
  if (options.columns <= 0 || options.cell.width <= 0 || options.cell.height <= 0 ||
      options.maxImageWidth <= 0 || options.maxRows == 0) {
    fail(ErrorCode::INVALID_DOCUMENT, "Invalid layout geometry or row limit");
  }

  Layout layout;
  layout.options = options;

  for (std::size_t block = 0; block < document.blocks.size(); ++block) {
    layout.starts.push_back(layout.rows.size());

    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[block])) {
      if (paragraph->preformatted)
        layoutPreformatted(layout, *paragraph, block);
      else
        layoutParagraph(layout, *paragraph, block);
    } else {
      layoutImage(layout, std::get<ImageBlock>(document.blocks[block]), block, imageSize);
    }

    layout.lengths.push_back(layout.rows.size() - layout.starts.back());
  }

  return layout;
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
