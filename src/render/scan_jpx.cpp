// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "scan_jpx.hpp"
#include "reader/document.hpp"
#include <openjpeg.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string_view>

namespace reader {
namespace {
using Bytes = std::span<const std::uint8_t>;
constexpr std::size_t MAX_SAMPLES = 32 * 1024 * 1024;
constexpr std::size_t MAX_ENCODED = 64 * 1024 * 1024;
constexpr std::size_t MAX_TILES = 4096;
constexpr std::size_t MAX_SIDE = 32768;

[[noreturn]] void invalid() {
  throw ReaderError(ErrorCode::INVALID_IMAGE, "Invalid PDF JPEG 2000 stream or inconsistent sample geometry");
}

void checkStop(std::stop_token stop) {
  if (stop.stop_requested()) {
    throw ReaderError(ErrorCode::IO_ERROR, "PDF page rendering cancelled");
  }
}

unsigned word(Bytes bytes, std::size_t pos) {
  return (unsigned(bytes[pos]) << 8) | bytes[pos + 1];
}

std::uint32_t field(Bytes bytes, std::size_t pos) {
  return (std::uint32_t(word(bytes, pos)) << 16) | word(bytes, pos + 2);
}

// The PDF color space determines how to interpret the sample planes. In
// particular, applying a JP2 palette here and a PDF lookup later is incorrect.
Bytes codestream(Bytes data) {
  constexpr std::size_t BOX_HEADER = 8;
  constexpr std::size_t MAX_BOXES = 256;
  constexpr std::string_view SIGNATURE{"\0\0\0\x0c" "jP  \r\n\x87\n", 12};

  if (data.size() >= 2 && word(data, 0) == 0xff4f) {
    return data;
  }

  if (data.size() < SIGNATURE.size() || std::memcmp(data.data(), SIGNATURE.data(), SIGNATURE.size()) != 0) {
    invalid();
  }

  Bytes result;
  std::size_t boxes{};

  while (!data.empty()) {
    if (data.size() < BOX_HEADER || ++boxes > MAX_BOXES) {
      invalid();
    }

    const auto length = field(data, 0);
    const auto size = length ? static_cast<std::size_t>(length) : data.size();
    if (size < BOX_HEADER || size > data.size()) {
      invalid();
    }

    if (std::memcmp(data.data() + 4, "jp2c", 4) == 0) {
      if (!result.empty() || size == BOX_HEADER) {
        invalid();
      }

      result = data.subspan(BOX_HEADER, size - BOX_HEADER);
    }

    data = data.subspan(size);
  }

  return result;
}

// Inspect the mandatory SOC/SIZ markers before the codec allocates a tile
// grid. The sample layout must match the one already admitted by Reader.
void checkGrid(Bytes bytes, std::size_t width, std::size_t height, unsigned components) {
  constexpr std::size_t GRID_HEADER = 42;
  constexpr std::size_t PLANE_HEADER = 3;
  const auto size = GRID_HEADER + PLANE_HEADER * components;

  if (bytes.size() < size + 2 || field(bytes, 0) != 0xff4fff51 || word(bytes, 4) != size - 4 ||
      word(bytes, bytes.size() - 2) != 0xffd9 || field(bytes, 8) != width || field(bytes, 12) != height ||
      field(bytes, 16) || field(bytes, 20) || field(bytes, 32) || field(bytes, 36) || word(bytes, 40) != components) {
    invalid();
  }

  const auto tileWidth = field(bytes, 24), tileHeight = field(bytes, 28);

  if (!tileWidth || !tileHeight || tileWidth > MAX_SIDE || tileHeight > MAX_SIDE ||
      (1 + (width - 1) / tileWidth) > MAX_TILES / (1 + (height - 1) / tileHeight)) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "JPEG 2000 tile grid exceeds the PDF decoder profile");
  }

  for (auto i = GRID_HEADER; i < size; i += PLANE_HEADER) {
    if (bytes[i] != 7 || bytes[i + 1] != 1 || bytes[i + 2] != 1) {
      throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Expected unsigned full-resolution 8-bit JPEG 2000 samples");
    }
  }
}

struct Input {
  Bytes bytes;
  std::stop_token stop;
  std::size_t position{};

  static OPJ_SIZE_T read(void *buffer, OPJ_SIZE_T size, void *user) noexcept {
    auto &source = *static_cast<Input *>(user);
    const auto count = std::min(size, source.bytes.size() - source.position);

    if (source.stop.stop_requested() || !count) {
      return static_cast<OPJ_SIZE_T>(-1);
    }

    std::memcpy(buffer, source.bytes.data() + source.position, count);
    source.position += count;

    return count;
  }

  static OPJ_BOOL seek(OPJ_OFF_T offset, void *user) noexcept {
    auto &source = *static_cast<Input *>(user);

    if (source.stop.stop_requested() || offset < 0 || static_cast<std::uint64_t>(offset) > source.bytes.size()) {
      return OPJ_FALSE;
    }

    source.position = static_cast<std::size_t>(offset);

    return OPJ_TRUE;
  }

  static OPJ_OFF_T skip(OPJ_OFF_T delta, void *user) noexcept {
    auto &source = *static_cast<Input *>(user);

    if (delta < -static_cast<OPJ_OFF_T>(source.position) ||
        delta > static_cast<OPJ_OFF_T>(source.bytes.size() - source.position)) {
      return -1;
    }

    return seek(static_cast<OPJ_OFF_T>(source.position) + delta, user) ? delta : -1;
  }
};

void checkPlanes(const opj_image_t &image, std::size_t width, std::size_t height, unsigned components, bool decoded) {
  if (image.x0 || image.y0 || image.x1 != width || image.y1 != height || image.numcomps != components || !image.comps) {
    invalid();
  }

  for (unsigned c = 0; c < components; ++c) {
    const auto &plane = image.comps[c];

    if (plane.w != width || plane.h != height || plane.dx != 1 || plane.dy != 1 || plane.prec != 8 || plane.sgnd ||
        (decoded && !plane.data)) {
      invalid();
    }
  }
}
} // namespace

std::vector<std::uint8_t> decodeScanJpx(Bytes data, std::size_t width, std::size_t height, unsigned components,
                                        std::stop_token stop) {
  checkStop(stop);

  if (components != 1 && components != 3 && components != 4) {
    invalid();
  }

  if (!width || !height || width > MAX_SIDE || height > MAX_SIDE || width > MAX_SAMPLES / components / height ||
      data.size() > MAX_ENCODED) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "PDF JPEG 2000 sample limit exceeded");
  }

  Input input{codestream(data), stop};
  checkGrid(input.bytes, width, height, components);

  using Stream = std::unique_ptr<opj_stream_t, decltype(&opj_stream_destroy)>;
  using Codec = std::unique_ptr<opj_codec_t, decltype(&opj_destroy_codec)>;
  using Planes = std::unique_ptr<opj_image_t, decltype(&opj_image_destroy)>;
  Stream stream(opj_stream_default_create(OPJ_TRUE), opj_stream_destroy);
  Codec codec(opj_create_decompress(OPJ_CODEC_J2K), opj_destroy_codec);

  if (!stream || !codec) {
    throw std::bad_alloc();
  }

  opj_stream_set_user_data(stream.get(), &input, nullptr);
  opj_stream_set_user_data_length(stream.get(), input.bytes.size());
  opj_stream_set_read_function(stream.get(), Input::read);
  opj_stream_set_seek_function(stream.get(), Input::seek);
  opj_stream_set_skip_function(stream.get(), Input::skip);

  opj_dparameters_t parameters{};
  opj_set_default_decoder_parameters(&parameters);

  if (!opj_setup_decoder(codec.get(), &parameters) || !opj_decoder_set_strict_mode(codec.get(), OPJ_TRUE)) {
    invalid();
  }

  opj_image_t *raw{};
  const auto header = opj_read_header(stream.get(), codec.get(), &raw);
  Planes image(raw, opj_image_destroy);
  checkStop(stop);

  if (!header || !image) {
    invalid();
  }

  checkPlanes(*image, width, height, components, false);

  const bool decoded = opj_decode(codec.get(), stream.get(), image.get()) &&
                       opj_end_decompress(codec.get(), stream.get());
  checkStop(stop);

  if (!decoded) {
    invalid();
  }

  checkPlanes(*image, width, height, components, true);
  std::vector<std::uint8_t> pixels(width * height * components);

  for (std::size_t y = 0; y < height; ++y) {
    checkStop(stop);

    for (unsigned c = 0; c < components; ++c) {
      const auto *row = image->comps[c].data + y * width;
      auto offset = y * width * components + c;

      for (std::size_t x = 0; x < width; ++x, offset += components) {
        pixels[offset] = static_cast<std::uint8_t>(std::clamp(row[x], 0, 255));
      }
    }
  }

  return pixels;
}
} // namespace reader
