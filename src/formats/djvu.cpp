// Copyright (c) 2026 ttldtor.
// Copyright (c) 2026 Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Container layouts and palette handling follow the public DjVu specification
// and selected MIT djvu-rs 0.46.0 production sources; see THIRD_PARTY_NOTICES.md.

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "reader/djvu.hpp"
#include "djvu/codec.hpp"
#include "djvu/jb2.hpp"
#include "reader/image.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>

#ifdef _WIN32
#  include <windows.h>
#endif

namespace reader {
namespace {
namespace fs = std::filesystem;
using djvu::Bytes;
constexpr unsigned MAX_INCLUDE_DEPTH = 64;
constexpr unsigned MAX_OUTLINE_DEPTH = 64;
constexpr std::uint64_t HASH_OFFSET = 14695981039346656037ULL;
constexpr std::uint64_t HASH_PRIME = 1099511628211ULL;

[[noreturn]] void fail(ErrorCode code, const char *message) {
  throw ReaderError(code, message);
}

void cancelled(std::stop_token stop) {
  if (stop.stop_requested()) {
    fail(ErrorCode::IO_ERROR, "DjVu rendering cancelled");
  }
}

struct Stamp {
  std::uintmax_t bytes{};
  fs::file_time_type modified;
  bool operator==(const Stamp &) const = default;
};

Stamp stamp(const fs::path &path) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);

  if (error || !fs::is_regular_file(status) || fs::is_symlink(status)) {
    fail(ErrorCode::IO_ERROR, "DjVu source is no longer an ordinary file");
  }

  const auto size = fs::file_size(path, error);

  if (error) {
    fail(ErrorCode::IO_ERROR, "Cannot inspect DjVu source length");
  }

  const auto modified = fs::last_write_time(path, error);

  if (error) {
    fail(ErrorCode::IO_ERROR, "Cannot inspect DjVu source modification time");
  }

  return {size, modified};
}

void hash(std::uint64_t &value, std::uint64_t part) {
  for (unsigned byte = 0; byte < sizeof(part); ++byte) {
    value ^= (part >> (byte * 8)) & 0xff;
    value *= HASH_PRIME;
  }
}

class MetadataBudget {
public:
  explicit MetadataBudget(std::size_t limit) : left_(limit) {
  }

  void take(std::size_t bytes) {
    if (bytes > left_) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu metadata byte limit exceeded");
    }

    left_ -= bytes;
  }

private:
  std::size_t left_{};
};

std::string displayText(std::string_view input, MetadataBudget &budget) {
  std::string result;

  for (std::size_t i = 0; i < input.size();) {
    const auto first = static_cast<unsigned char>(input[i]);
    std::size_t count = first < 0x80                     ? 1
                        : first >= 0xc2 && first <= 0xdf ? 2
                        : first >= 0xe0 && first <= 0xef ? 3
                        : first >= 0xf0 && first <= 0xf4 ? 4
                                                         : 0;
    std::uint32_t scalar = count == 1 ? first : first & (0x7f >> count);
    bool valid = count != 0 && count <= input.size() - i;

    for (std::size_t j = 1; valid && j < count; ++j) {
      const auto byte = static_cast<unsigned char>(input[i + j]);
      valid = (byte & 0xc0) == 0x80;
      scalar = (scalar << 6) | (byte & 0x3f);
    }

    valid = valid &&
            (count == 1 || scalar >= (count == 2   ? 0x80U
                                      : count == 3 ? 0x800U
                                                   : 0x10000U)) &&
            scalar <= 0x10ffff && !(scalar >= 0xd800 && scalar <= 0xdfff);

    if (!valid) {
      budget.take(3);
      result += "\xef\xbf\xbd";
      ++i;
      continue;
    }

    if (scalar < 0x20 || (scalar >= 0x7f && scalar <= 0x9f)) {
      budget.take(1);
      result += ' ';
    } else {
      budget.take(count);
      result.append(input.substr(i, count));
    }

    i += count;
  }

  return result;
}

std::uint32_t integer(Bytes bytes, std::size_t at, unsigned count) {
  if (at > bytes.size() || count > bytes.size() - at) {
    djvu::invalid("Truncated DjVu integer");
  }

  std::uint32_t value{};

  for (unsigned i = 0; i < count; ++i) {
    value = (value << 8) | bytes[at + i];
  }

  return value;
}

std::string_view text(Bytes bytes) {
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

struct Chunk {
  std::array<char, 4> tag{};
  Bytes data;
  std::size_t offset{};

  bool is(std::string_view name) const noexcept {
    return std::string_view(tag.data(), tag.size()) == name;
  }
};

struct Form {
  std::array<char, 4> type{};
  std::vector<Chunk> chunks;

  bool is(std::string_view name) const noexcept {
    return std::string_view(type.data(), type.size()) == name;
  }
};

Form parseForm(Bytes input, std::size_t offset, MetadataBudget &budget) {
  if (offset > input.size() || input.size() - offset < 12 || text(input.subspan(offset, 4)) != "FORM") {
    djvu::invalid("Invalid DjVu FORM header");
  }

  const auto length = integer(input, offset + 4, 4);

  if (length < 4 || length > input.size() - offset - 8) {
    djvu::invalid("DjVu FORM length exceeds its source");
  }

  Form form;
  std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(offset + 8), 4, form.type.begin());
  const auto end = offset + 8 + length;
  auto position = offset + 12;

  while (position < end) {
    if (end - position < 8) {
      djvu::invalid("Truncated DjVu chunk header");
    }

    const auto size = integer(input, position + 4, 4);

    if (size > end - position - 8) {
      djvu::invalid("DjVu chunk length exceeds its FORM");
    }

    budget.take(sizeof(Chunk));
    Chunk chunk;
    std::copy_n(input.begin() + static_cast<std::ptrdiff_t>(position), 4, chunk.tag.begin());
    chunk.data = input.subspan(position + 8, size);
    chunk.offset = position;
    form.chunks.push_back(chunk);
    position += 8 + size;

    // Writers commonly omit the terminal odd-chunk pad; only advance over
    // padding that belongs to this FORM, never into its parent's next chunk.
    if ((size & 1) != 0 && position < end) {
      ++position;
    }
  }

  return form;
}

const Chunk *find(const Form &form, std::string_view name) {
  const Chunk *found{};

  for (const auto &chunk : form.chunks) {
    if (chunk.is(name)) {
      if (found) {
        djvu::invalid("Duplicate singleton DjVu chunk");
      }

      found = &chunk;
    }
  }

  return found;
}

struct Geometry {
  std::uint32_t width{};
  std::uint32_t height{};
  unsigned rotation{};
  double gamma{2.2};
};

Geometry geometry(const Form &form) {
  Geometry result;

  if (const auto *info = find(form, "INFO")) {
    const auto bytes = info->data;
    result.width = integer(bytes, 0, 2);
    result.height = integer(bytes, 2, 2);

    auto version = bytes.size() >= 5 ? static_cast<unsigned>(bytes[4]) : 0;

    if (bytes.size() >= 6 && bytes[5] != 0xff) {
      version |= static_cast<unsigned>(bytes[5]) << 8;
    }

    if (version >= 50) {
      fail(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported DjVu document version");
    }

    if (bytes.size() > 8) {
      result.gamma = std::clamp(bytes[8] / 10.0, 0.3, 5.0);
    }

    if (bytes.size() > 9) {
      const auto flags = bytes[9] & 7;
      result.rotation = flags == 5 ? 1 : flags == 2 ? 2 : flags == 6 ? 3 : 0;
    }
  } else if (form.is("PM44") || form.is("BM44")) {
    const auto found = std::ranges::find_if(form.chunks, [&](const Chunk &chunk) {
      return chunk.is(form.is("PM44") ? "PM44" : "BM44");
    });

    if (found == form.chunks.end()) {
      djvu::invalid("Legacy DjVu wavelet page has no image chunk");
    }

    result.width = integer(found->data, 4, 2);
    result.height = integer(found->data, 6, 2);
  } else {
    djvu::invalid("DjVu page has no INFO chunk");
  }

  if (!result.width || !result.height) {
    djvu::invalid("DjVu page has zero dimensions");
  }

  return result;
}

struct Component {
  std::string id;
  Form form;
  std::optional<std::size_t> page;
};

std::string_view readString(Bytes bytes, std::size_t &position) {
  if (position > bytes.size()) {
    djvu::invalid("Truncated DjVu component string");
  }

  const auto rest = text(bytes.subspan(position));
  const auto end = rest.find('\0');

  if (end == std::string_view::npos) {
    djvu::invalid("Unterminated DjVu component string");
  }

  position += end + 1;

  return rest.substr(0, end);
}

class DjvuSource final : public PageSource {
public:
  DjvuSource(fs::path path, DjvuOptions options) : path_(std::move(path)), options_(options), stamp_(stamp(path_)) {
    if (!stamp_.bytes || stamp_.bytes > options_.maxFileBytes ||
        stamp_.bytes > static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max())) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu source exceeds the configured input limit");
    }

    data_.resize(static_cast<std::size_t>(stamp_.bytes));
    std::ifstream file(path_, std::ios::binary);

    if (!file || !file.read(reinterpret_cast<char *>(data_.data()), static_cast<std::streamsize>(data_.size()))) {
      fail(ErrorCode::IO_ERROR, "Cannot read complete DjVu source");
    }

    MetadataBudget budget(options_.maxMetadataBytes);
    const auto name = path_.stem().u8string();
    title_ = displayText({reinterpret_cast<const char *>(name.data()), name.size()}, budget);
    djvu::Context context({}, options_.maxDecoderBytes, options_.maxDecodeWork, options_.maxSourcePixels);
    const auto input = Bytes(data_);
    const auto start = input.size() >= 4 && text(input.first(4)) == "AT&T" ? 4U : 0U;
    const auto root = parseForm(input, start, budget);

    if (root.is("DJVM")) {
      indexBundle(root, context, budget);
    } else if (root.is("DJVU") || root.is("PM44") || root.is("BM44")) {
      budget.take(sizeof(Component));
      components_.push_back({"page-1", root, {}});
    } else {
      fail(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported DjVu root FORM type");
    }

    for (std::size_t i = 0; i < components_.size(); ++i) {
      auto &component = components_[i];

      if (!component.id.empty()) {
        budget.take(sizeof(std::pair<const std::string, std::size_t>) + component.id.size() + 3 * sizeof(void *));

        if (!ids_.emplace(component.id, i).second) {
          djvu::invalid("Ambiguous duplicate DjVu component id");
        }
      }

      if (!component.form.is("DJVU") && !component.form.is("PM44") && !component.form.is("BM44")) {
        continue;
      }

      if (pages_.size() >= options_.maxPages) {
        fail(ErrorCode::LIMIT_EXCEEDED, "DjVu page count exceeds the configured limit");
      }

      const auto dimensions = geometry(component.form);
      const auto index = pages_.size();
      const auto pageId = "page-" + std::to_string(index + 1);
      budget.take(sizeof(PageInfo) + sizeof(Geometry) + sizeof(std::size_t) + pageId.size());
      component.page = index;
      pages_.push_back({pageId, 0});
      dimensions_.push_back(dimensions);
      pageComponents_.push_back(i);
      hash(fingerprint_, dimensions.width);
      hash(fingerprint_, dimensions.height);
      hash(fingerprint_, dimensions.rotation);
    }

    if (pages_.empty()) {
      djvu::invalid("DjVu document contains no pages");
    }

    indexOutline(root, context, budget);
    hash(fingerprint_, stamp_.bytes);
    hash(fingerprint_, static_cast<std::uint64_t>(stamp_.modified.time_since_epoch().count()));
    checkStamp();
  }

  const fs::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::DJVU;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return fingerprint_;
  }

  std::span<const PageOutline> outline() const noexcept override {
    return outline_;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t page, const Limits &limits, const PagePixelAdmission &admit,
                                             std::stop_token stop) const override {
    if (page >= pages_.size()) {
      djvu::invalid("DjVu page index is out of range");
    }

    cancelled(stop);
    checkStamp();
    const auto size = dimensions_[page];
    const auto rotatedWidth = size.rotation % 2 ? size.height : size.width;
    const auto rotatedHeight = size.rotation % 2 ? size.width : size.height;
    auto reduction = std::max(options_.subsample, MIN_DJVU_SUBSAMPLE);

    if (options_.subsample == AUTO_DJVU_SUBSAMPLE) {
      while (reduction < MAX_DJVU_SUBSAMPLE) {
        const auto columns = (rotatedWidth + reduction - 1) / reduction;
        const auto rows = (rotatedHeight + reduction - 1) / reduction;

        if (columns <= limits.maxImagePixels / rows) {
          break;
        }

        ++reduction;
      }
    }

    const auto width = (rotatedWidth + reduction - 1) / reduction;
    const auto height = (rotatedHeight + reduction - 1) / reduction;

    if (size.width > options_.maxSourcePixels / size.height) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu source dimensions exceed the decoder pixel limit");
    }

    if (!admit || width > limits.maxImagePixels / height) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu page exceeds the configured output pixel limit");
    }

    const auto bytes = static_cast<std::size_t>(width) * height * 3;
    admit(bytes);
    cancelled(stop);
    auto output = std::make_shared<RgbImage>();
    output->size = {static_cast<int>(width), static_cast<int>(height)};
    output->pixels.resize(bytes);
    djvu::Context context(stop, options_.maxDecoderBytes, options_.maxDecodeWork, options_.maxSourcePixels);
    context.checkPixels(size.width, size.height);
    djvu::Vector<const Chunk *> chunks(&context.memory);
    djvu::Vector<std::size_t> active(&context.memory);
    collect(pageComponents_[page], chunks, active, context);
    djvu::Vector<Bytes> background(&context.memory), foreground(&context.memory);
    Bytes maskBytes, paletteBytes;
    std::optional<djvu::Jb2Dictionary> dictionary;

    for (const auto *chunk : chunks) {
      context.step();

      if (chunk->is("Djbz")) {
        auto next = djvu::decodeJb2Dictionary(chunk->data, dictionary ? &*dictionary : nullptr, context);
        dictionary = std::move(next);
      } else if (chunk->is("Sjbz")) {
        if (!maskBytes.empty()) {
          djvu::invalid("Duplicate DjVu JB2 image chunk");
        }

        maskBytes = chunk->data;
      } else if (chunk->is("BG44") || chunk->is("PM44") || chunk->is("BM44")) {
        background.push_back(chunk->data);
      } else if (chunk->is("FG44")) {
        foreground.push_back(chunk->data);
      } else if (chunk->is("FGbz")) {
        if (!paletteBytes.empty()) {
          djvu::invalid("Duplicate DjVu foreground palette");
        }

        paletteBytes = chunk->data;
      } else if (chunk->is("Smmr") || chunk->is("BGjp") || chunk->is("FGjp")) {
        fail(ErrorCode::UNSUPPORTED_FORMAT, "This DjVu page uses an unsupported image codec");
      }
    }

    std::optional<djvu::Jb2Image> mask;
    std::optional<djvu::Raster> bg, fg;

    if (!maskBytes.empty()) {
      mask.emplace(djvu::decodeJb2(maskBytes, dictionary ? &*dictionary : nullptr, context, !paletteBytes.empty()));

      if (mask->width != size.width || mask->height != size.height) {
        djvu::invalid("DjVu JB2 image dimensions disagree with INFO");
      }
    }

    if (!background.empty()) {
      bg.emplace(djvu::decodeIw44(background, context, waveletReduction(background, reduction, size.width)));
    }

    if (!foreground.empty()) {
      fg.emplace(djvu::decodeIw44(foreground, context, waveletReduction(foreground, reduction, size.width)));
    }

    auto palette = parsePalette(paletteBytes, context);
    std::array<std::uint8_t, 256> gamma{};

    for (std::size_t i = 0; i < gamma.size(); ++i) {
      gamma[i] =
        static_cast<std::uint8_t>(std::clamp(std::lround(std::pow(i / 255.0, size.gamma / 2.2) * 255.0), 0L, 255L));
    }

    const auto unrotatedWidth = (size.width + reduction - 1) / reduction;
    const auto unrotatedHeight = (size.height + reduction - 1) / reduction;
    const auto area = static_cast<unsigned>(reduction * reduction);

    for (std::uint32_t y = 0; y < height; ++y) {
      context.step();

      for (std::uint32_t x = 0; x < width; ++x) {
        const auto blockX = size.rotation == 1   ? y
                            : size.rotation == 2 ? unrotatedWidth - 1 - x
                            : size.rotation == 3 ? unrotatedWidth - 1 - y
                                                 : x;
        const auto blockY = size.rotation == 1   ? unrotatedHeight - 1 - x
                            : size.rotation == 2 ? unrotatedHeight - 1 - y
                            : size.rotation == 3 ? x
                                                 : y;
        // JB2's sampling lattice originates at the bottom edge. An odd source
        // height therefore has a partial top cell, not a partial bottom cell.
        const auto top =
          static_cast<std::int64_t>(size.height) - static_cast<std::int64_t>(unrotatedHeight - blockY) * reduction;
        std::array<unsigned, 3> sum{};

        for (int dy = 0; dy < reduction; ++dy) {
          const auto sourceRow = top + dy;

          for (int dx = 0; dx < reduction; ++dx) {
            const auto sourceColumn = blockX * reduction + dx;
            std::array<std::uint8_t, 3> color{255, 255, 255};

            if (sourceColumn < size.width && sourceRow >= 0 && sourceRow < size.height) {
              const auto sourceX = static_cast<std::uint32_t>(sourceColumn);
              const auto sourceY = static_cast<std::uint32_t>(sourceRow);
              color = bg ? sample(*bg, sourceX, sourceY, size.width, size.height) : color;
              const auto sourceIndex = static_cast<std::size_t>(sourceY) * size.width + sourceX;
              const auto stride = (size.width + 7) / 8;
              const bool black =
                mask &&
                ((mask->packedBitmap[static_cast<std::size_t>(sourceY) * stride + sourceX / 8] >> (7 - sourceX % 8)) &
                 1);

              if (black) {
                if (!palette.colors.empty()) {
                  std::size_t colorIndex{};

                  if (!palette.indices.empty()) {
                    const auto blit = mask->blitIndex[sourceIndex];

                    if (blit < 0 || static_cast<std::size_t>(blit) >= palette.indices.size()) {
                      djvu::invalid("DjVu foreground palette lacks a blit color");
                    }

                    colorIndex = palette.indices[static_cast<std::size_t>(blit)];
                  }

                  color = palette.colors[colorIndex];
                } else {
                  color =
                    fg ? sample(*fg, sourceX, sourceY, size.width, size.height) : std::array<std::uint8_t, 3>{0, 0, 0};
                }
              }
            }

            for (unsigned channel = 0; channel < 3; ++channel) {
              sum[channel] += gamma[color[channel]];
            }
          }
        }

        const auto target = (static_cast<std::size_t>(y) * width + x) * 3;

        for (unsigned channel = 0; channel < 3; ++channel) {
          output->pixels[target + channel] = static_cast<std::uint8_t>((sum[channel] + (area - 1) / 2) / area);
        }
      }
    }

    cancelled(stop);
    checkStamp();

    return output;
  }

private:
  struct Palette {
    djvu::Vector<std::array<std::uint8_t, 3>> colors;
    djvu::Vector<std::uint16_t> indices;

    explicit Palette(djvu::MemoryBudget *memory) : colors(memory), indices(memory) {
    }
  };

  static unsigned waveletReduction(std::span<const Bytes> chunks, int reduction, std::uint32_t pageWidth) {
    const auto nativeWidth = integer(chunks.front(), 4, 2);
    const auto requested = static_cast<std::uint64_t>(nativeWidth) * reduction / pageWidth;
    unsigned result = 1;

    while (result < 16 && result * 2 <= requested) {
      result *= 2;
    }

    return result;
  }

  static Palette parsePalette(Bytes bytes, djvu::Context &context) {
    Palette result(&context.memory);

    if (bytes.empty()) {
      return result;
    }

    if (bytes.size() < 3 || (bytes[0] & 0x7f) != 0) {
      fail(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported or truncated DjVu palette version");
    }

    const auto colors = integer(bytes, 1, 2);
    const auto colorEnd = 3 + static_cast<std::size_t>(colors) * 3;

    if (!colors || colorEnd > bytes.size()) {
      djvu::invalid("Truncated DjVu foreground palette");
    }

    result.colors.reserve(colors);

    for (std::size_t i = 3; i < colorEnd; i += 3) {
      result.colors.push_back({bytes[i + 2], bytes[i + 1], bytes[i]});
    }

    if ((bytes[0] & 0x80) != 0) {
      const auto entries = integer(bytes, colorEnd, 3);
      const auto data = djvu::decodeBzz(bytes.subspan(colorEnd + 3), context, static_cast<std::size_t>(entries) * 2);

      if (data.size() != static_cast<std::size_t>(entries) * 2) {
        djvu::invalid("Truncated DjVu palette color indices");
      }

      result.indices.reserve(entries);

      for (std::size_t i = 0; i < data.size(); i += 2) {
        const auto index = integer(data, i, 2);

        if (index >= colors) {
          djvu::invalid("DjVu palette index is out of range");
        }

        result.indices.push_back(static_cast<std::uint16_t>(index));
      }
    }

    return result;
  }

  static std::array<std::uint8_t, 3> sample(const djvu::Raster &raster, std::uint32_t x, std::uint32_t y,
                                            std::uint32_t pageWidth, std::uint32_t pageHeight) {
    const auto px = std::clamp((x + 0.5) * raster.width / pageWidth - 0.5, 0.0, raster.width - 1.0);
    const auto py = std::clamp((y + 0.5) * raster.height / pageHeight - 0.5, 0.0, raster.height - 1.0);
    const auto x0 = static_cast<std::uint32_t>(px), y0 = static_cast<std::uint32_t>(py);
    const auto x1 = std::min(x0 + 1, raster.width - 1), y1 = std::min(y0 + 1, raster.height - 1);
    const auto fx = px - x0, fy = py - y0;
    std::array<std::uint8_t, 3> color{};

    for (std::size_t c = 0; c < color.size(); ++c) {
      const auto at = [&](std::uint32_t column, std::uint32_t row) {
        return raster.rgb[(static_cast<std::size_t>(row) * raster.width + column) * 3 + c];
      };
      color[c] = static_cast<std::uint8_t>(std::clamp(std::lround((at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) +
                                                                  (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy),
                                                      0L, 255L));
    }

    return color;
  }

  void collect(std::size_t index, djvu::Vector<const Chunk *> &chunks, djvu::Vector<std::size_t> &active,
               djvu::Context &context) const {
    context.step();

    if (active.size() >= MAX_INCLUDE_DEPTH || std::ranges::find(active, index) != active.end()) {
      djvu::invalid("Cyclic or over-deep DjVu include graph");
    }

    active.push_back(index);

    for (const auto &chunk : components_[index].form.chunks) {
      if (chunk.is("INCL")) {
        auto id = text(chunk.data);

        while (!id.empty() && (id.back() == '\0' || id.back() == ' ' || id.back() == '\n' || id.back() == '\r')) {
          id.remove_suffix(1);
        }

        const auto found = ids_.find(id);

        if (found == ids_.end()) {
          fail(ErrorCode::UNSUPPORTED_FORMAT, "DjVu references an unavailable external component");
        }

        collect(found->second, chunks, active, context);
      }
    }

    for (const auto &chunk : components_[index].form.chunks) {
      if (!chunk.is("INCL")) {
        chunks.push_back(&chunk);
      }
    }

    active.pop_back();
  }

  void indexBundle(const Form &root, djvu::Context &context, MetadataBudget &budget) {
    const auto *directory = find(root, "DIRM");

    if (!directory || directory->data.size() < 3) {
      djvu::invalid("DjVu bundle has no valid DIRM directory");
    }

    const auto bytes = directory->data;

    if ((bytes[0] & 0x80) == 0) {
      fail(ErrorCode::UNSUPPORTED_FORMAT, "Indirect DjVu documents are unsupported; open a bundled file");
    }

    if ((bytes[0] & 0x7f) != 1) {
      fail(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported DjVu directory version");
    }

    const auto count = integer(bytes, 1, 2);
    const auto metadataStart = 3 + static_cast<std::size_t>(count) * 4;

    if (!count || count > options_.maxPages) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu component count exceeds the configured limit");
    }

    if (metadataStart >= bytes.size()) {
      djvu::invalid("Truncated DjVu directory offsets");
    }

    const auto metadata = djvu::decodeBzz(bytes.subspan(metadataStart), context, options_.maxMetadataBytes);

    if (metadata.size() < count * 4) {
      djvu::invalid("Truncated DjVu directory metadata");
    }

    auto position = static_cast<std::size_t>(count) * 4;
    std::map<std::size_t, const Chunk *> forms;

    for (const auto &chunk : root.chunks) {
      if (chunk.is("FORM")) {
        budget.take(sizeof(std::pair<const std::size_t, const Chunk *>) + 3 * sizeof(void *));
        forms.emplace(chunk.offset, &chunk);
      }
    }

    std::set<std::size_t> seen;

    for (std::size_t i = 0; i < count; ++i) {
      context.step();
      const auto offset = integer(bytes, 3 + i * 4, 4);
      const auto found = forms.find(offset);

      if (found == forms.end() || !seen.insert(offset).second) {
        djvu::invalid("DjVu directory references an invalid or duplicate FORM offset");
      }

      const auto id = readString(metadata, position);
      const auto flags = metadata[count * 3 + i];

      if ((flags & 0x80) != 0) {
        (void)readString(metadata, position);
      }

      if ((flags & 0x40) != 0) {
        (void)readString(metadata, position);
      }

      budget.take(sizeof(Component) + id.size() + 4 * sizeof(void *));
      components_.push_back({std::string(id), parseForm(data_, offset, budget), {}});
    }
  }

  void indexOutline(const Form &root, djvu::Context &context, MetadataBudget &budget) {
    const auto *chunk = find(root, "NAVM");

    if (!chunk) {
      return;
    }

    const auto bytes = djvu::decodeBzz(chunk->data, context, options_.maxMetadataBytes);
    const auto count = integer(bytes, 0, 2);

    if (count > options_.maxOutlineEntries) {
      fail(ErrorCode::LIMIT_EXCEEDED, "DjVu outline entry limit exceeded");
    }

    std::vector<unsigned> remaining;
    auto position = std::size_t{2};

    for (std::size_t i = 0; i < count; ++i) {
      context.step();

      while (!remaining.empty() && remaining.back() == 0) {
        remaining.pop_back();
      }

      const auto depth = static_cast<unsigned>(remaining.size());

      if (depth > MAX_OUTLINE_DEPTH) {
        fail(ErrorCode::LIMIT_EXCEEDED, "DjVu outline depth limit exceeded");
      }

      if (!remaining.empty()) {
        --remaining.back();
      }

      const auto children = integer(bytes, position++, 1);
      const auto titleLength = integer(bytes, position, 3);
      position += 3;

      if (titleLength > bytes.size() - std::min(position, bytes.size())) {
        djvu::invalid("Truncated DjVu bookmark title");
      }

      const auto titleBytes = text(Bytes(bytes).subspan(position, titleLength));
      position += titleLength;
      const auto urlLength = integer(bytes, position, 3);
      position += 3;

      if (urlLength > bytes.size() - std::min(position, bytes.size())) {
        djvu::invalid("Truncated DjVu bookmark target");
      }

      const auto url = text(Bytes(bytes).subspan(position, urlLength));
      position += urlLength;
      std::optional<std::size_t> target;

      if (url.starts_with('#')) {
        const auto name = url.substr(1);
        std::size_t number{};
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), number);

        if (parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size() && number > 0 &&
            number <= pages_.size()) {
          target = number - 1;
        } else if (const auto found = ids_.find(name); found != ids_.end()) {
          target = components_[found->second].page;
        }
      }

      if (target) {
        budget.take(sizeof(PageOutline));
        auto title = displayText(titleBytes, budget);

        if (!title.empty()) {
          outline_.push_back({std::move(title), *target, depth});
        }
      }

      if (children) {
        remaining.push_back(children);
      }
    }

    if (std::ranges::any_of(remaining, [](unsigned count) {
          return count != 0;
        })) {
      djvu::invalid("DjVu bookmark children exceed the declared node count");
    }
  }

  void checkStamp() const {
    if (stamp(path_) != stamp_) {
      fail(ErrorCode::IO_ERROR, "DjVu source changed after indexing");
    }
  }

  fs::path path_;
  DjvuOptions options_;
  Stamp stamp_;
  std::vector<std::uint8_t> data_;
  std::string title_;
  std::vector<Component> components_;
  std::map<std::string, std::size_t, std::less<>> ids_;
  std::vector<PageInfo> pages_;
  std::vector<Geometry> dimensions_;
  std::vector<std::size_t> pageComponents_;
  std::vector<PageOutline> outline_;
  std::uint64_t fingerprint_{HASH_OFFSET};
};
} // namespace

std::shared_ptr<const PageSource> openDjvu(const fs::path &path, DjvuOptions options) {
  if (options.subsample < AUTO_DJVU_SUBSAMPLE || options.subsample > MAX_DJVU_SUBSAMPLE || !options.maxFileBytes ||
      !options.maxPages || !options.maxMetadataBytes || !options.maxOutlineEntries || !options.maxDecoderBytes ||
      !options.maxDecodeWork || !options.maxSourcePixels) {
    fail(ErrorCode::LIMIT_EXCEEDED,
         "DjVu limits must be positive and source subsample must be auto or between 1 and 16");
  }

  std::error_code error;
  const auto status = fs::symlink_status(path, error);

  if (error || !fs::is_regular_file(status) || fs::is_symlink(status)) {
    fail(ErrorCode::IO_ERROR, "Cannot open ordinary DjVu source file");
  }

#ifdef _WIN32
  const auto attributes = GetFileAttributesW(path.c_str());

  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
    fail(ErrorCode::INVALID_DOCUMENT, "DjVu source must not be a reparse point");
  }
#endif

  const auto canonical = fs::canonical(path, error);

  if (error) {
    fail(ErrorCode::IO_ERROR, "Cannot resolve DjVu source path");
  }

  return std::make_shared<DjvuSource>(canonical, options);
}
} // namespace reader
