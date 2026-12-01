// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <portals/text.hpp>
#include <reader/text.hpp>

namespace reader {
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

std::string sanitizeText(std::string_view text) {
  auto valid = portals::GraphemeText::from(text);

  if (!valid) {
    throw ReaderError(valid.error().kind == portals::TextErrorKind::INVALID_UTF8 ? ErrorCode::INVALID_DOCUMENT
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
  std::string text;

  for (const auto &span : paragraph.spans) {
    text += paragraph.preformatted ? sanitizePreformattedText(span.text) : sanitizeText(span.text);
  }

  return text;
}

} // namespace reader
