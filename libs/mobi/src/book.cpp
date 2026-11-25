// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

#include "detail.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace mobi {
namespace {
using namespace detail;
constexpr std::size_t PDB_HEADER_SIZE = 78;
constexpr std::size_t RECORD_INDEX_SIZE = 8;
constexpr std::size_t PALMDOC_SIZE = 16;
constexpr std::uint32_t EXTH_FLAG = 0x40;

bool begins(std::span<const std::uint8_t> bytes, std::string_view magic) {
  return bytes.size() >= magic.size() && std::equal(magic.begin(), magic.end(), bytes.begin());
}

void validateLimits(const Limits &limits) {
  const std::array values{limits.maxInputBytes,    limits.maxExpandedBytes, limits.maxResourceBytes,
                          limits.maxMetadataBytes, limits.maxRecords,       limits.maxResources,
                          limits.maxSections,      limits.maxIndexEntries,  limits.maxRecursionDepth,
                          limits.maxWorkUnits};

  if (std::ranges::find(values, 0) != values.end()) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI limits must be positive");
  }
}

void readRecords(Context &context) {
  const auto bytes = context.input;

  slice(bytes, 0, PDB_HEADER_SIZE);

  if (!begins(slice(bytes, 60, 8), "BOOKMOBI")) {
    throw Error(ErrorCode::UNSUPPORTED_FORMAT, "Input is not a BOOK/MOBI Palm database");
  }

  const auto count = u16(bytes, 76);

  if (count == 0) {
    throw Error(ErrorCode::INVALID_DATA, "Empty MOBI record table");
  }

  if (count > context.budget.limits.maxRecords) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI record count limit exceeded");
  }

  const auto tableEnd = checkedAdd(PDB_HEADER_SIZE, count * RECORD_INDEX_SIZE);

  slice(bytes, 0, tableEnd);
  context.budget.addWork(count);
  context.records.reserve(count);

  for (std::size_t index = 0; index < count; ++index) {
    const auto start = u32(bytes, PDB_HEADER_SIZE + index * RECORD_INDEX_SIZE);
    const auto end = index + 1 < count
                       ? static_cast<std::size_t>(u32(bytes, PDB_HEADER_SIZE + (index + 1) * RECORD_INDEX_SIZE))
                       : bytes.size();

    if (start < tableEnd || start > end || end > bytes.size()) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid Palm database record extent");
    }

    context.records.push_back({start, end - start});
  }
}

void readExth(Context &context, std::span<const std::uint8_t> record) {
  context.exth.clear();

  if ((context.field(128, 0) & EXTH_FLAG) == 0) {
    return;
  }

  const auto start = context.header.size();
  const auto prefix = slice(record, start, 12);

  if (!begins(prefix, "EXTH")) {
    throw Error(ErrorCode::INVALID_DATA, "Missing EXTH header");
  }

  const auto length = u32(prefix, 4);
  const auto count = u32(prefix, 8);

  if (length < 12 || count > (length - 12) / 8) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid EXTH dimensions");
  }

  const auto exth = slice(record, start, length);
  std::size_t offset = 12;

  context.budget.addEntries(count);
  context.budget.addWork(length);

  for (std::size_t index = 0; index < count; ++index) {
    const auto type = u32(exth, offset);
    const auto size = u32(exth, checkedAdd(offset, 4));

    if (size < 8) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid EXTH entry length");
    }

    const auto payload = slice(exth, checkedAdd(offset, 8), size - 8);

    context.budget.addMetadata(payload.size());
    context.exth[type].emplace_back(payload.begin(), payload.end());
    offset = checkedAdd(offset, size);
  }
}

void selectHeader(Context &context, std::size_t index) {
  context.baseRecord = index;

  const auto record = context.record(0);

  slice(record, 0, PALMDOC_SIZE);

  // Reject encryption before interpreting any compressed text or dictionary.
  if (u16(record, 12) != 0) {
    throw Error(ErrorCode::UNSUPPORTED_ENCRYPTION, "Encrypted MOBI text is unsupported");
  }

  if (!begins(slice(record, PALMDOC_SIZE, 8), "MOBI")) {
    throw Error(ErrorCode::INVALID_DATA, "Missing MOBI header");
  }

  const auto mobiLength = u32(record, 20);

  if (mobiLength < 116) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI header is too short");
  }

  // Optional fields are read only inside the declared header, never title/EXTH bytes.
  context.header = slice(record, 0, checkedAdd(PALMDOC_SIZE, mobiLength));
  context.version = u32(context.header, 36);
  context.encoding = u32(context.header, 28);
  context.textRecords = u16(context.header, 8);
  context.resourceStart = context.field(108);

  if (context.textRecords == 0 || context.textRecords >= context.records.size() - index) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid MOBI text record count");
  }

  if (context.encoding != 65001 && context.encoding != 1252) {
    throw Error(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported MOBI text encoding");
  }

  const auto drmOffset = context.field(164);
  const auto drmCount = context.field(168, 0);

  if ((drmOffset != NO_RECORD && drmOffset != 0) || (drmCount != NO_RECORD && drmCount != 0)) {
    throw Error(ErrorCode::UNSUPPORTED_ENCRYPTION, "MOBI DRM records are unsupported");
  }

  readExth(context, record);
}

std::string exthText(Context &context, std::uint32_t type) {
  const auto found = context.exth.find(type);

  if (found == context.exth.end() || found->second.empty()) {
    return {};
  }

  return decodeText(found->second.front(), context.encoding, context.budget);
}

Metadata readMetadata(Context &context) {
  Metadata result;

  const auto title = slice(context.record(0), context.field(84, 0), context.field(88, 0));

  context.budget.addMetadata(title.size());
  result.title = decodeText(title, context.encoding, context.budget);

  if (auto fullTitle = exthText(context, 503); !fullTitle.empty()) {
    result.title = std::move(fullTitle);
  }

  if (const auto authors = context.exth.find(100); authors != context.exth.end()) {
    for (const auto &author : authors->second) {
      result.authors.push_back(decodeText(author, context.encoding, context.budget));
    }
  }

  result.identifier = exthText(context, 104);

  if (result.identifier.empty()) {
    result.identifier = exthText(context, 113);
  }

  result.language = exthText(context, 524);

  if (result.language.empty()) {
    // MOBI locale uses the Windows primary language identifier in its low byte.
    switch (context.field(92, 0) & 0xff) {
    case 7:
      result.language = "de";

      break;
    case 9:
      result.language = "en";

      break;
    case 10:
      result.language = "es";

      break;
    case 12:
      result.language = "fr";

      break;
    case 16:
      result.language = "it";

      break;
    case 17:
      result.language = "ja";

      break;
    case 18:
      result.language = "ko";

      break;
    case 25:
      result.language = "ru";

      break;
    case 4:
      result.language = "zh";

      break;
    default:
      break;
    }
  }

  return result;
}

bool flatHtml(const Context &context) {
  // Flat compatibility has no structural flow validation. Explicit multi-flow
  // declarations must take the KF8 reconstruction path, including its errors.
  if (context.field(196, 0) > 1) {
    return false;
  }

  if (context.header.size() < 256 || context.field(248) != NO_RECORD || context.field(252) != NO_RECORD) {
    return false;
  }

  std::string_view text(reinterpret_cast<const char *>(context.text.data()), context.text.size());

  return text.find("<html") != std::string_view::npos || text.find("<HTML") != std::string_view::npos;
}
} // namespace

Book parse(std::span<const std::uint8_t> input, Limits limits) {
  validateLimits(limits);

  if (input.size() > limits.maxInputBytes) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "MOBI input limit exceeded");
  }

  Context context(input, limits);

  readRecords(context);
  selectHeader(context, 0);

  const auto originalResources = context.resourceStart;

  if (originalResources != NO_RECORD &&
      (originalResources <= context.textRecords || originalResources >= context.records.size())) {
    throw Error(ErrorCode::INVALID_DATA, "MOBI resources overlap text or exceed record table");
  }

  Book book;

  if (context.version < 8) {
    if (const auto boundary = context.exth.find(121); boundary != context.exth.end()) {
      if (boundary->second.size() != 1 || boundary->second.front().size() != 4) {
        throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 boundary EXTH record");
      }

      const auto index = u32(boundary->second.front(), 0);

      if (index != NO_RECORD) {
        if (index == 0) {
          throw Error(ErrorCode::INVALID_DATA, "KF8 boundary points at legacy header");
        }

        selectHeader(context, index);

        if (context.version < 8) {
          throw Error(ErrorCode::INVALID_DATA, "KF8 boundary does not select a KF8 header");
        }

        context.resourceStart = originalResources;
        book.hybrid = true;
      }
    }
  }

  book.format = context.version >= 8 ? Format::KF8 : Format::MOBI6;
  book.metadata = readMetadata(context);

  loadText(context);

  auto draft = book.format == Format::KF8 && !flatHtml(context) ? readKf8(context) : readLegacy(context);

  return finalize(context, std::move(draft), std::move(book));
}
} // namespace mobi
