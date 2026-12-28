// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "position_codec.hpp"
#include <charconv>
#include <cmath>
#include <limits>

namespace reader::detail {
namespace {
constexpr std::size_t MAX_BLOCK = 1000000;
constexpr std::uint32_t MAX_GENERATED_IMAGE_FRACTION = 65536;
constexpr int MIN_COLUMNS = 10;
constexpr int MAX_COLUMNS = 200;

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

template <typename T> bool parseNumber(const char *text, T &value) {
  if (!text || !*text)
    return false;
  auto end = text + std::char_traits<char>::length(text);
  auto result = std::from_chars(text, end, value);
  return result.ec == std::errc{} && result.ptr == end;
}
} // namespace

bool validReadingPosition(const ReadingPosition &position) {
  auto alignment = position.alignment;

  return position.anchor.block <= MAX_BLOCK && std::isfinite(position.anchor.fraction) &&
         position.anchor.fraction >= 0 && position.anchor.fraction <= 1 && position.pageId.size() <= 4096 &&
         position.pageView.zoomPercent >= 25 && position.pageView.zoomPercent <= 800 &&
         position.pageView.offsetX >= 0 && position.pageView.offsetY >= 0 && position.pageView.offsetX <= 131072 &&
         position.pageView.offsetY <= 131072 && (!position.textByteOffset || position.pageId.empty()) &&
         (!position.sourceByteOffset || (!position.textByteOffset && position.pageId.empty())) &&
         (!position.generatedImageFraction ||
          (*position.generatedImageFraction <= MAX_GENERATED_IMAGE_FRACTION && !position.textByteOffset &&
           !position.sourceByteOffset && position.pageId.empty() && position.comicFingerprint == 0)) &&
         (position.pageView.fit == PageFit::PAGE || position.pageView.fit == PageFit::WIDTH ||
          position.pageView.fit == PageFit::ACTUAL) &&
         position.columns >= MIN_COLUMNS && position.columns <= MAX_COLUMNS &&
         (alignment == Alignment::LEFT || alignment == Alignment::CENTER || alignment == Alignment::RIGHT ||
          alignment == Alignment::JUSTIFY);
}

std::optional<ReadingPosition> readPositionNode(pugi::xml_node root, const PositionSource *source, bool parsed) {
  const std::string_view version = root.attribute("version").value();
  const auto malformed = [&]() -> std::optional<ReadingPosition> {
    if (version == "6") {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT,
                        "Malformed version-six reading position; existing state was preserved.");
    }

    return std::nullopt;
  };

  if (!parsed)
    return malformed();

  if (!root ||
      (version != "1" && version != "2" && version != "3" && version != "4" && version != "5" && version != "6")) {
    return std::nullopt;
  }

  if (version == "6" && (!root.attribute("source") || !*root.attribute("source").value()))
    return malformed();

  if (source->path != root.attribute("source").value())
    return std::nullopt;

  std::uintmax_t savedSize{};
  decltype(source->modified) modified{};
  ReadingPosition position;
  int alignment{}, images{};

  // A valid fingerprint mismatch is stale state, not a malformed record to protect from reset.
  if (!parseNumber(root.attribute("size").value(), savedSize))
    return malformed();

  if (savedSize != source->size)
    return std::nullopt;

  if (!parseNumber(root.attribute("mtime").value(), modified))
    return malformed();

  if (modified != source->modified)
    return std::nullopt;

  if ((version == "6" && !root.attribute("page")) ||
      !parseNumber(root.attribute("block").value(), position.anchor.block) ||
      !parseNumber(root.attribute("fraction").value(), position.anchor.fraction) ||
      !parseNumber(root.attribute("alignment").value(), alignment) || alignment < 0 || alignment > 3 ||
      !parseNumber(root.attribute("columns").value(), position.columns) ||
      !parseNumber(root.attribute("images").value(), images) || (images != 0 && images != 1)) {
    return malformed();
  }

  if (version == "2" || version == "3" || version == "4" || version == "5" || version == "6") {
    int fit{};
    position.pageId = root.attribute("page").value();
    if (!parseNumber(root.attribute("fit").value(), fit) || fit < 0 || fit > 2 ||
        !parseNumber(root.attribute("zoom").value(), position.pageView.zoomPercent) ||
        !parseNumber(root.attribute("pan_x").value(), position.pageView.offsetX) ||
        !parseNumber(root.attribute("pan_y").value(), position.pageView.offsetY) ||
        !parseNumber(root.attribute("manifest").value(), position.comicFingerprint))
      return malformed();

    position.pageView.fit = static_cast<PageFit>(fit);
  }

  if (version == "6") {
    if (!parseNumber(root.attribute("block_layout").value(), position.blockLayoutVersion) ||
        position.blockLayoutVersion == 0) {
      return malformed();
    }

    const std::string_view kind = root.attribute("position_kind").value();
    const bool text = kind == "text";
    const bool sourceByte = kind == "source";
    const bool generated = kind == "generated";

    if ((kind != "legacy" && !text && !sourceByte && !generated) ||
        text != static_cast<bool>(root.attribute("text_byte")) ||
        sourceByte != static_cast<bool>(root.attribute("source_byte")) ||
        generated != static_cast<bool>(root.attribute("generated_image_fraction"))) {
      return malformed();
    }

    if (text) {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("text_byte").value(), offset))
        return malformed();

      position.textByteOffset = offset;
    }

    if (sourceByte) {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("source_byte").value(), offset))
        return malformed();

      position.sourceByteOffset = offset;
    }

    if (generated) {
      std::uint32_t fraction{};

      if (!parseNumber(root.attribute("generated_image_fraction").value(), fraction))
        return malformed();

      position.generatedImageFraction = fraction;
    }
  } else {
    if (root.attribute("block_layout") || root.attribute("position_kind"))
      return std::nullopt;

    if (version == "3") {
      std::uint64_t offset{};

      if (!parseNumber(root.attribute("text_byte").value(), offset))
        return std::nullopt;

      position.textByteOffset = offset;
    }
    if (version == "4") {
      std::uint64_t offset{};

      if (root.attribute("text_byte") || !parseNumber(root.attribute("source_byte").value(), offset)) {
        return std::nullopt;
      }

      position.sourceByteOffset = offset;
    } else if (root.attribute("source_byte")) {
      return std::nullopt;
    }

    if (version == "5") {
      std::uint32_t fraction{};

      if (root.attribute("text_byte") || !parseNumber(root.attribute("generated_image_fraction").value(), fraction)) {
        return std::nullopt;
      }

      position.generatedImageFraction = fraction;
    } else if (root.attribute("generated_image_fraction")) {
      return std::nullopt;
    }
  }

  position.alignment = static_cast<Alignment>(alignment);
  position.images = images != 0;
  if (!validReadingPosition(position))
    return malformed();

  return position;
}

void writePositionNode(pugi::xml_node root, const PositionSource *source, const ReadingPosition &position) {
  if (!validReadingPosition(position))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading position");
  const auto attribute = [&](const char *name, const std::string &value) {
    auto item = root.append_attribute(name);

    if (!item || !item.set_value(value.c_str()))
      ioError("Cannot allocate position XML");
  };

  attribute("version", position.blockLayoutVersion       ? "6"
                       : position.generatedImageFraction ? "5"
                       : position.sourceByteOffset       ? "4"
                       : position.textByteOffset         ? "3"
                                                         : "2");
  if (position.blockLayoutVersion != 0) {
    attribute("block_layout", std::to_string(position.blockLayoutVersion));
    attribute("position_kind", position.generatedImageFraction ? "generated"
                               : position.sourceByteOffset     ? "source"
                               : position.textByteOffset       ? "text"
                                                               : "legacy");
  }

  if (position.generatedImageFraction) {
    attribute("generated_image_fraction", std::to_string(*position.generatedImageFraction));
  }
  if (position.sourceByteOffset) {
    attribute("source_byte", std::to_string(*position.sourceByteOffset));
  }

  if (position.textByteOffset)
    attribute("text_byte", std::to_string(*position.textByteOffset));
  attribute("source", source->path);
  attribute("size", std::to_string(source->size));
  attribute("mtime", std::to_string(source->modified));
  attribute("block", std::to_string(position.anchor.block));
  char fraction[64];

  auto result = std::to_chars(fraction, fraction + sizeof(fraction), position.anchor.fraction,
                              std::chars_format::general, std::numeric_limits<double>::max_digits10);

  if (result.ec != std::errc{})
    ioError("Cannot encode position fraction");
  attribute("fraction", std::string(fraction, result.ptr));
  attribute("alignment", std::to_string(static_cast<int>(position.alignment)));
  attribute("columns", std::to_string(position.columns));
  attribute("images", position.images ? "1" : "0");
  attribute("page", position.pageId);
  attribute("fit", std::to_string(static_cast<int>(position.pageView.fit)));
  attribute("zoom", std::to_string(position.pageView.zoomPercent));
  attribute("pan_x", std::to_string(position.pageView.offsetX));
  attribute("pan_y", std::to_string(position.pageView.offsetY));
  attribute("manifest", std::to_string(position.comicFingerprint));
}
} // namespace reader::detail
