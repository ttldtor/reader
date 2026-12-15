// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <reader/csv_window_model.hpp>
#include <reader/text.hpp>

#include <algorithm>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace reader {
namespace {
constexpr std::size_t MODEL_METADATA_BYTES = 4096;

static_assert(sizeof(CsvWindowModel) <= MODEL_METADATA_BYTES,
              "CSV window model metadata allowance must cover the snapshot object");

constexpr std::string_view RANGE_ERROR = "CSV window range is outside the snapshot";

std::size_t addSize(std::size_t left, std::size_t right) {
  if (right > std::numeric_limits<std::size_t>::max() - left) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window model storage accounting overflow");
  }

  return left + right;
}

std::size_t multiplySize(std::size_t value, std::size_t count) {
  if (count != 0 && value > std::numeric_limits<std::size_t>::max() / count) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window model storage accounting overflow");
  }

  return value * count;
}

std::size_t utf8PrefixEnd(std::string_view cell, std::size_t limit) noexcept {
  std::size_t index = 0;

  while (index < limit) {
    const auto byte = static_cast<unsigned char>(cell[index]);
    std::size_t length = 1;

    if (byte >= 0x80) {
      if (byte >= 0xc2 && byte <= 0xdf) {
        length = 2;
      } else if (byte >= 0xe0 && byte <= 0xef) {
        length = 3;
      } else if (byte >= 0xf0 && byte <= 0xf4) {
        length = 4;
      } else {
        // Invalid leading bytes stay in the retained prefix so sanitizeText reports them.
        return limit;
      }
    }

    if (length > limit - index) {
      return index;
    }

    index += length;
  }

  return index;
}
} // namespace

std::string csvCellPreview(std::string_view cell, std::size_t maxBytes) {
  const auto limit = std::min(cell.size(), maxBytes);

  const bool cut = limit < cell.size();

  const auto retained = cut ? utf8PrefixEnd(cell, limit) : limit;
  const auto prefix = cell.substr(0, retained);
  std::string escaped;

  escaped.reserve(prefix.size());

  for (const char value : prefix) {
    switch (value) {
    case '\r':
      escaped += "\\r";

      break;
    case '\n':
      escaped += "\\n";

      break;
    case '\t':
      escaped += "\\t";

      break;
    default:
      escaped.push_back(value);

      break;
    }
  }

  auto result = sanitizeText(escaped);

  if (cut) {
    result += "\xE2\x80\xA6";
  }

  return result;
}

CsvWindowModel::CsvWindowModel(std::uint64_t modelRevision, portals::SourceCredit credit,
                               std::shared_ptr<const CsvWindow> window,
                               std::vector<portals::ModelRow<CsvTableRow>> rows)
    : ModelSnapshot<CsvTableRow>(modelRevision, static_cast<std::uint64_t>(window->rows().size())),
      credit_(std::move(credit)), window_(std::move(window)), rows_(std::move(rows)) {
}

std::shared_ptr<const CsvWindowModel> CsvWindowModel::create(std::shared_ptr<const CsvWindow> window,
                                                             std::uint64_t modelRevision) {
  if (!window || modelRevision == 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "CSV window model requires a sealed window and nonzero revision");
  }

  const auto records = window->rows();
  const auto epoch = window->info().sourceEpoch;

  if (epoch == 0) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "CSV window model requires a nonzero source epoch");
  }

  if constexpr (sizeof(std::size_t) > sizeof(std::uint64_t)) {
    if (records.size() > std::numeric_limits<std::uint64_t>::max()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window row count exceeds the RowId range");
    }
  }

  auto budget = window->budget();

  if (!budget) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "CSV window model requires a shared source budget root");
  }

  const auto vectorBytes = multiplySize(records.size(), sizeof(portals::ModelRow<CsvTableRow>));
  const auto reservationBytes = addSize(MODEL_METADATA_BYTES, vectorBytes);
  auto admitted = budget->reserve({.bytes = reservationBytes});

  if (!admitted) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window model storage exceeds the shared source budget");
  }

  portals::SourceCredit credit = std::move(*admitted);

  std::vector<portals::ModelRow<CsvTableRow>> rows;

  rows.reserve(records.size());

  for (const auto &record : records) {
    if (record.ordinal == std::numeric_limits<std::uint64_t>::max()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "CSV window row ordinal cannot form a RowId");
    }

    rows.push_back(portals::ModelRow<CsvTableRow>{
      portals::RowId{record.ordinal + 1, epoch},
      CsvTableRow{&record},
    });
  }

  return std::shared_ptr<const CsvWindowModel>(
    new CsvWindowModel(modelRevision, std::move(credit), std::move(window), std::move(rows)));
}

std::shared_ptr<const CsvWindow> CsvWindowModel::window() const noexcept {
  return window_;
}

portals::ModelRows<CsvTableRow> CsvWindowModel::read(portals::RowRange range) const {
  const auto count = static_cast<std::uint64_t>(rows_.size());

  if (range.first > count) {
    return {portals::RangeState::FAILED, {}, RANGE_ERROR};
  }

  const auto first = static_cast<std::size_t>(range.first);

  if (range.count > rows_.size() - first) {
    return {portals::RangeState::FAILED, {}, RANGE_ERROR};
  }

  return {
    portals::RangeState::READY, std::span<const portals::ModelRow<CsvTableRow>>(rows_).subspan(first, range.count), {}};
}

portals::RowLookup CsvWindowModel::locateRow(portals::RowId id) const {
  if (id.value == 0 || id.generation == 0) {
    return {portals::RowLookupState::NOT_FOUND, 0};
  }

  // A sealed window admits records in ascending ordinal order, so RowId values are sorted.
  const auto found = std::lower_bound(rows_.begin(), rows_.end(), id.value,
                                      [](const portals::ModelRow<CsvTableRow> &row, std::uint64_t value) {
                                        return row.id.value < value;
                                      });

  if (found == rows_.end() || !(found->id == id)) {
    return {portals::RowLookupState::NOT_FOUND, 0};
  }

  return {portals::RowLookupState::FOUND, static_cast<std::uint64_t>(found - rows_.begin())};
}
} // namespace reader
