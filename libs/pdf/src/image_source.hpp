// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "graphics_resources.hpp"
#include "image_samples.hpp"

namespace reader_pdf::detail {
namespace {
void faxParameters(const Resources &r, const Dictionary &values, Scan &scan, unsigned bits) {
  if (r.budget.limits.basicStructureOnly) {
    fail(ErrorCode::UNSUPPORTED, "CCITT Fax requires the extended PDF image profile");
  }
  if (bits != 1 || scan.components != 1 || scan.palette) {
    fail(ErrorCode::UNSUPPORTED, "CCITT Fax requires one-bit grayscale samples");
  }

  auto &options = scan.faxOptions;
  options.k = 0;
  std::size_t columns = 1728;
  std::size_t rows{};
  if (const auto *parameters = optional(values, "DecodeParms")) {
    const auto &p = r.resolve(*parameters);
    const auto &entry = p.kind == Kind::ARRAY && p.array.size() == 1 ? r.resolve(p.array[0]) : p;
    if (entry.kind != Kind::NULL_VALUE) {
      const auto &fields = r.dictionary(entry);
      keys(fields, {"K", "EndOfLine", "EncodedByteAlign", "Columns", "Rows", "EndOfBlock", "BlackIs1",
                    "DamagedRowsBeforeError"});
      if (const auto *v = optional(fields, "K")) {
        const auto n = scalar(r, *v);
        if (n != std::trunc(n) || n < -2147483647 || n > 2147483647) {
          fail(ErrorCode::INVALID, "Invalid CCITT Fax dimensional coding mode");
        }
        options.k = static_cast<int>(n);
      }
      const auto boolean = [&](std::string_view key, bool &result) {
        if (const auto *v = optional(fields, key)) {
          const auto &flag = r.resolve(*v);
          if (flag.kind != Kind::BOOLEAN) {
            fail(ErrorCode::INVALID, "Invalid CCITT Fax flag");
          }
          result = flag.number != 0;
        }
      };
      boolean("EndOfLine", options.endOfLine);
      boolean("EncodedByteAlign", options.byteAlign);
      boolean("EndOfBlock", options.endOfBlock);
      boolean("BlackIs1", options.blackIs1);
      if (const auto *v = optional(fields, "Columns")) {
        columns = positive(r.resolve(*v));
      }
      if (const auto *v = optional(fields, "Rows")) {
        rows = boundedInteger(r, *v, static_cast<unsigned>(scan.height));
      }
      if (const auto *v = optional(fields, "DamagedRowsBeforeError"); v && boundedInteger(r, *v, 2147483647) != 0) {
        fail(ErrorCode::UNSUPPORTED, "Damaged CCITT Fax row recovery is unsupported");
      }
    }
  }

  if (columns != scan.width || (rows && rows != scan.height)) {
    fail(ErrorCode::INVALID, "CCITT Fax geometry differs from the PDF image");
  }
}

void jbig2Parameters(const Resources &r, const Dictionary &values, Scan &scan, unsigned bits) {
  if (r.budget.limits.basicStructureOnly || bits != 1 || scan.components != 1) {
    fail(ErrorCode::UNSUPPORTED, "JBIG2 requires one-bit single-channel samples in the extended profile");
  }
  const auto *parameters = optional(values, "DecodeParms");
  if (!parameters) {
    return;
  }
  const auto &p = r.resolve(*parameters);
  const auto &entry = p.kind == Kind::ARRAY && p.array.size() == 1 ? r.resolve(p.array[0]) : p;
  if (entry.kind == Kind::NULL_VALUE) {
    return;
  }
  const auto &fields = r.dictionary(entry);
  keys(fields, {"JBIG2Globals"});
  if (const auto *globals = optional(fields, "JBIG2Globals")) {
    const auto &object = r.stream(*globals);
    keys(object.value.dictionary, {"Length", "Filter"});
    r.budget.allocate(sizeof(std::vector<std::uint8_t>) + 64);
    scan.jbig2Globals = std::make_shared<const std::vector<std::uint8_t>>(r.read(object));
  }
}

bool imageFilter(const Resources &r, const Dictionary &values, Scan &scan) {
  bool outerFlate{};
  if (const auto *filter = optional(values, "Filter")) {
    const auto &v = r.resolve(*filter);
    outerFlate = v.kind == Kind::ARRAY && v.array.size() == 2 && named(r.resolve(v.array[0]), "FlateDecode") &&
                 named(r.resolve(v.array[1]), "DCTDecode");
    const auto &name = outerFlate                                     ? r.resolve(v.array[1])
                       : v.kind == Kind::ARRAY && v.array.size() == 1 ? r.resolve(v.array[0])
                                                                      : v;
    if (named(name, "DCTDecode")) {
      scan.encoding = ImageEncoding::JPEG;
    } else if (named(name, "FlateDecode")) {
      scan.encoding = ImageEncoding::FLATE;
    } else if (named(name, "CCITTFaxDecode")) {
      scan.fax = true;
    } else if (named(name, "JBIG2Decode")) {
      scan.jbig2 = true;
    } else if (named(name, "JPXDecode")) {
      scan.encoding = ImageEncoding::JPX;
    } else {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image filter");
    }
  }

  if (outerFlate && r.budget.limits.basicStructureOnly) {
    fail(ErrorCode::UNSUPPORTED, "Filtered JPEG requires the extended PDF image profile");
  }

  return outerFlate;
}

// The adapter's JPEG decoder chooses RGB from component identifiers or an
// Adobe transform-zero marker without JFIF. Honor an explicit PDF transform
// only when it agrees with that concrete decoder path.
bool jpegRgb(const Resources &r, const Scan &scan) {
  const auto bytes = r.bytes.subspan(scan.offset, scan.length);
  if (bytes.size() < 4 || bytes[0] != 255 || bytes[1] != 216) {
    fail(ErrorCode::INVALID, "Invalid PDF JPEG header");
  }

  bool jfif{}, rgb{};
  int adobe = -1;
  std::size_t position = 2;
  while (position < bytes.size()) {
    r.budget.charge();
    if (bytes[position++] != 255) {
      fail(ErrorCode::INVALID, "Invalid PDF JPEG marker");
    }
    while (position < bytes.size() && bytes[position] == 255) {
      ++position;
    }
    if (position == bytes.size()) {
      fail(ErrorCode::INVALID, "Truncated PDF JPEG marker");
    }

    const auto marker = bytes[position++];
    if (marker == 218 || marker == 217) {
      break;
    }
    if (marker == 1 || (marker >= 208 && marker <= 215)) {
      continue;
    }
    if (bytes.size() - position < 2) {
      fail(ErrorCode::INVALID, "Truncated PDF JPEG segment");
    }

    const auto length = (std::size_t(bytes[position]) << 8) | bytes[position + 1];
    if (length < 2 || length > bytes.size() - position) {
      fail(ErrorCode::INVALID, "Invalid PDF JPEG segment length");
    }

    const auto segment = bytes.subspan(position + 2, length - 2);
    if (marker == 224 && segment.size() >= 5 && std::equal(segment.begin(), segment.begin() + 5, "JFIF")) {
      jfif = true;
    }
    if (marker == 238 && segment.size() >= 12 && std::equal(segment.begin(), segment.begin() + 6, "Adobe")) {
      adobe = segment[11];
    }
    if ((marker == 192 || marker == 193 || marker == 194) && segment.size() >= 15 && segment[5] == 3) {
      rgb = segment[6] == 'R' && segment[9] == 'G' && segment[12] == 'B';
    }

    position += length;
  }

  return rgb || (adobe == 0 && !jfif);
}

unsigned imagePredictor(const Resources &r, const Dictionary &values, const Scan &scan, unsigned bits,
                        bool outerFlate) {
  unsigned predictor = 1;
  if (const auto *parameters = optional(values, "DecodeParms")) {
    const auto &resolved = r.resolve(*parameters);
    if (r.budget.limits.basicStructureOnly && resolved.kind != Kind::NULL_VALUE) {
      fail(ErrorCode::UNSUPPORTED, "Decode parameters require the extended PDF image profile");
    }
    if (outerFlate && resolved.kind != Kind::NULL_VALUE) {
      if (resolved.kind != Kind::ARRAY || resolved.array.size() != 2) {
        fail(ErrorCode::UNSUPPORTED, "Expected two PDF filter parameter entries");
      }

      for (const auto &entry : resolved.array) {
        const auto &param = r.resolve(entry);
        if (param.kind != Kind::NULL_VALUE && (param.kind != Kind::DICTIONARY || !param.dictionary.empty())) {
          fail(ErrorCode::UNSUPPORTED, "Filtered JPEG requires default PDF decode parameters");
        }
      }
    }

    const auto &params =
      resolved.kind == Kind::ARRAY && resolved.array.size() == 1 ? r.resolve(resolved.array[0]) : resolved;

    if (!outerFlate && params.kind != Kind::NULL_VALUE) {
      const auto &fields = r.dictionary(params);
      if (scan.encoding == ImageEncoding::JPEG) {
        keys(fields, {"ColorTransform", "Columns", "Rows", "Colors", "QFactor"});
        for (const auto &[key, expected] : {std::pair<std::string_view, std::size_t>{"Columns", scan.width},
                                            {"Rows", scan.height},
                                            {"Colors", scan.components}}) {
          if (const auto *v = optional(fields, key); v && positive(r.resolve(*v)) != expected) {
            fail(ErrorCode::INVALID, "JPEG parameter geometry differs from the PDF image");
          }
        }
        if (const auto *q = optional(fields, "QFactor")) {
          const auto quality = scalar(r, *q);
          if (quality <= 0 || quality > 1) {
            fail(ErrorCode::INVALID, "Invalid JPEG quality metadata");
          }
        }
        if (const auto *v = optional(fields, "ColorTransform")) {
          const auto transform = boundedInteger(r, *v, 1);
          if (scan.components != 1 && scan.components != 3) {
            fail(ErrorCode::UNSUPPORTED, "JPEG transform requires gray or three-component samples");
          }
          if (scan.components == 3 && jpegRgb(r, scan) != (transform == 0)) {
            fail(ErrorCode::UNSUPPORTED, "PDF JPEG transform differs from the decoder profile");
          }
        }

        return 1;
      }

      keys(fields, {"Predictor", "Colors", "BitsPerComponent", "Columns"});
      if (!fields.empty() && scan.encoding != ImageEncoding::FLATE) {
        fail(ErrorCode::UNSUPPORTED, "PDF image predictor requires Flate encoding");
      }

      const auto parameter = [&](std::string_view key, std::size_t fallback) {
        const auto *v = optional(fields, key);
        return v ? positive(r.resolve(*v)) : fallback;
      };
      predictor = static_cast<unsigned>(parameter("Predictor", 1));
      if (predictor != 1 && predictor != 2 && (predictor < 10 || predictor > 15)) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image predictor");
      }

      if (predictor != 1 && (parameter("Colors", 1) != scan.components || parameter("BitsPerComponent", 8) != bits ||
                             parameter("Columns", 1) != scan.width)) {
        fail(ErrorCode::UNSUPPORTED, "PDF image predictor geometry differs from image samples");
      }
    }
  }

  return predictor;
}

void unwrapImageJpeg(const Resources &r, const Object &image, Scan &scan, unsigned bits) {
  if (bits != 8 || scan.stencil || !r.inflate) {
    fail(ErrorCode::UNSUPPORTED, "Filtered PDF JPEG requires eight-bit samples and explicit Flate expansion");
  }

  const auto cap = std::min(r.budget.limits.maxDecodedBytes, r.budget.limits.maxSyntaxBytes - r.budget.syntax);
  if (!cap) {
    fail(ErrorCode::LIMIT, "No storage for filtered PDF JPEG");
  }

  const auto input = r.bytes.subspan(image.streamOffset, image.streamLength);
  r.budget.charge(input.size());
  auto encoded = r.inflate(input, cap, r.budget.stop);
  cancelled(r.budget.stop);

  if (encoded.size() > cap) {
    fail(ErrorCode::LIMIT, "Filtered PDF JPEG exceeds its byte limit");
  }

  r.budget.allocate(encoded.size() + sizeof(std::vector<std::uint8_t>) + 64);
  r.budget.charge(encoded.size());
  scan.encoded = std::make_shared<const std::vector<std::uint8_t>>(std::move(encoded));
}

Scan imageSource(const Resources &r, const Object &image, bool maskImage = false) {
  const auto &values = image.value.dictionary;
  keys(values,
       {"Type", "Subtype", "Width", "Height", "ColorSpace", "BitsPerComponent", "Length", "Filter", "Interpolate",
        "Name", "Intent", "Decode", "DecodeParms", "SMaskInData", "ImageMask", "Metadata", "SMask", "CVJPX"});
  if (r.budget.limits.basicStructureOnly &&
      (optional(values, "ImageMask") || optional(values, "Metadata") || optional(values, "SMask"))) {
    fail(ErrorCode::UNSUPPORTED, "Image masks require the extended PDF image profile");
  }

  if (maskImage && (optional(values, "SMask") || !named(r.resolve(required(values, "ColorSpace")), "DeviceGray"))) {
    fail(ErrorCode::UNSUPPORTED, "PDF image soft mask requires plain DeviceGray without a nested mask");
  }

  Scan scan;
  if (const auto *mask = optional(values, "ImageMask")) {
    const auto &flag = r.resolve(*mask);
    if (flag.kind != Kind::BOOLEAN) {
      fail(ErrorCode::INVALID, "Invalid PDF image mask flag");
    }

    scan.stencil = flag.number != 0;
  }
  if (const auto *interpolate = optional(values, "Interpolate")) {
    const auto &flag = r.resolve(*interpolate);
    if (flag.kind != Kind::BOOLEAN) {
      fail(ErrorCode::INVALID, "Invalid PDF interpolation flag");
    }

    scan.interpolate = flag.number != 0;
  }

  scan.width = positive(r.resolve(required(values, "Width")));
  scan.height = positive(r.resolve(required(values, "Height")));
  scan.offset = image.streamOffset;
  scan.length = image.streamLength;
  const auto *precision = optional(values, "BitsPerComponent");
  const auto bits = precision ? positive(r.resolve(*precision)) : scan.stencil ? 1 : 0;
  if (bits != 8 && r.budget.limits.basicStructureOnly) {
    fail(ErrorCode::UNSUPPORTED, "Packed samples require the extended PDF image profile");
  }

  if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image sample precision");
  }

  if (scan.stencil) {
    if (bits != 1 || optional(values, "ColorSpace") || scan.interpolate) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported PDF image stencil profile");
    }

    scan.components = 1;
  } else {
    auto color = colorSpace(r, required(values, "ColorSpace"));
    if (color.process[0]) {
      fail(ErrorCode::UNSUPPORTED, "DeviceN image samples require a process mapping");
    }
    scan.components = color.components;
    scan.palette = std::move(color.palette);
    scan.indexed = color.indexed;
  }

  if (scan.indexed) {
    if (bits == 16) {
      fail(ErrorCode::UNSUPPORTED, "Indexed PDF images require at most eight bits");
    }

    scan.decode[1] = static_cast<double>((1u << bits) - 1);
  }

  if (const auto *mapping = optional(values, "Decode")) {
    auto mappingValues = numberArray(r, *mapping, 8);
    if (mappingValues.size() != scan.components * 2) {
      fail(ErrorCode::INVALID, "Invalid PDF image decode mapping");
    }

    if (scan.stencil && !(mappingValues == std::vector<double>{0, 1} || mappingValues == std::vector<double>{1, 0})) {
      fail(ErrorCode::INVALID, "Invalid PDF image stencil decode mapping");
    }

    std::copy(mappingValues.begin(), mappingValues.end(), scan.decode.begin());
  }

  const auto count = byteCount(scan.width, scan.height, scan.components, r.budget.limits.maxDecodedBytes);
  const auto outerFlate = imageFilter(r, values, scan);
  if (const auto *tag = optional(values, "CVJPX");
      tag && (r.budget.limits.basicStructureOnly || scan.encoding != ImageEncoding::JPX ||
              r.resolve(*tag).kind != Kind::BOOLEAN)) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported JPEG 2000 metadata");
  }
  if (const auto *mask = optional(values, "SMaskInData"); mask && scalar(r, *mask) != 0) {
    fail(ErrorCode::UNSUPPORTED, "Embedded JPEG 2000 alpha is unsupported");
  }

  if (const auto *mask = optional(values, "SMask"); mask && !named(*mask, "None")) {
    if (scan.stencil || maskImage) {
      fail(ErrorCode::UNSUPPORTED, "Unsupported nested or stencil image soft mask");
    }

    const auto &object = r.stream(*mask);
    const auto *subtype = optional(object.value.dictionary, "Subtype");
    if (!subtype || !named(r.resolve(*subtype), "Image")) {
      fail(ErrorCode::UNSUPPORTED, "PDF image soft mask must be an image");
    }

    r.budget.allocate(sizeof(Scan) + 64);
    scan.alpha = std::make_shared<const Scan>(imageSource(r, object, true));
    if (scan.alpha->stencil) {
      fail(ErrorCode::UNSUPPORTED, "PDF image soft mask cannot be a stencil");
    }
  }

  if (scan.jbig2) {
    jbig2Parameters(r, values, scan, static_cast<unsigned>(bits));
    return scan;
  }
  if (scan.fax) {
    faxParameters(r, values, scan, static_cast<unsigned>(bits));
    return scan;
  }
  const auto predictor = imagePredictor(r, values, scan, static_cast<unsigned>(bits), outerFlate);

  if (outerFlate) {
    unwrapImageJpeg(r, image, scan, static_cast<unsigned>(bits));
  }

  if (bits == 1 && scan.components == 1 && predictor == 1 && scan.encoding == ImageEncoding::FLATE) {
    // Keep scanned books as compressed source. The decoder receives byte-wide
    // packed rows only when the caller has admitted an output raster.
    scan.packedFlate = true;
  } else if (bits != 8 || predictor != 1 || scan.stencil) {
    if (scan.encoding && scan.encoding != ImageEncoding::FLATE) {
      fail(ErrorCode::UNSUPPORTED, "Packed image samples require raw or Flate encoding");
    }

    r.budget.allocate(sizeof(std::vector<std::uint8_t>) + 64);
    scan.samples = std::make_shared<const std::vector<std::uint8_t>>(
      imageSamples(r, image, scan, static_cast<unsigned>(bits), predictor));
    scan.encoding.reset();
  } else if (!scan.encoding && scan.length != count) {
    fail(ErrorCode::INVALID, "PDF image stream size mismatch");
  }

  return scan;
}

} // namespace
} // namespace reader_pdf::detail
