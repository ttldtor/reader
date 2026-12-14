// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/delimited_text.hpp"

#include <utility>

namespace reader {
namespace {
char delimiterCharacter(DelimitedTextDelimiter delimiter) {
  switch (delimiter) {
  case DelimitedTextDelimiter::COMMA:
    return ',';
  case DelimitedTextDelimiter::TAB:
    return '\t';
  }

  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text parser does not support the requested delimiter");
}
} // namespace

DelimitedTextParser::DelimitedTextParser(DelimitedTextDelimiter delimiter, DelimitedTextSink sink,
                                         DelimitedTextLimits limits)
    : delimiter_(delimiterCharacter(delimiter)), limits_(limits), sink_(std::move(sink)) {
  if (!sink_)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text parser requires a callable sink");

  if (limits_.maxFieldBytes == 0 || limits_.maxRecordBytes == 0 || limits_.maxColumns == 0)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text limits must be positive");
}

void DelimitedTextParser::feed(std::span<const std::uint8_t> bytes) {
  beginCall();

  try {
    process(bytes);
    active_ = false;
  } catch (...) {
    active_ = false;
    failed_ = true;
    throw;
  }
}

void DelimitedTextParser::finish() {
  beginCall();

  try {
    if (state_ == CellState::QUOTED)
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text has an unterminated quoted field at end of input");

    if (recordStarted_) {
      appendField();
      emitRecord();
    }

    skipLf_ = false;
    finished_ = true;
    active_ = false;
  } catch (...) {
    active_ = false;
    failed_ = true;
    throw;
  }
}

void DelimitedTextParser::beginCall() {
  if (active_)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text parser is not reentrant");

  if (failed_)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text parser is in a failed state");

  if (finished_)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text parser is already finished");

  active_ = true;
}

void DelimitedTextParser::process(std::span<const std::uint8_t> bytes) {
  for (const auto raw : bytes)
    consumeByte(raw);
}

void DelimitedTextParser::consumeByte(std::uint8_t raw) {
  if (skipLf_) {
    skipLf_ = false;

    if (raw == '\n')
      return;
  }

  if (raw == 0)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text contains binary NUL");

  if (raw == '\r' || raw == '\n') {
    if (state_ == CellState::QUOTED) {
      countRecordByte();
      appendFieldByte(static_cast<char>(raw));
    } else {
      if (raw == '\r')
        skipLf_ = true;

      terminateRecord();
    }

    return;
  }

  countRecordByte();
  const auto byte = static_cast<char>(raw);
  const bool isDelimiter = byte == delimiter_;

  switch (state_) {
  case CellState::AT_CELL_START:
    if (isDelimiter) {
      recordStarted_ = true;
      appendDelimitedField();
    } else if (byte == '"') {
      recordStarted_ = true;
      state_ = CellState::QUOTED;
    } else {
      recordStarted_ = true;
      state_ = CellState::UNQUOTED;
      appendFieldByte(byte);
    }

    break;
  case CellState::UNQUOTED:
    if (isDelimiter) {
      appendDelimitedField();
      state_ = CellState::AT_CELL_START;
    } else if (byte == '"') {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text has a quote in an unquoted field");
    } else {
      appendFieldByte(byte);
    }

    break;
  case CellState::QUOTED:
    if (byte == '"') {
      state_ = CellState::AFTER_QUOTE;
    } else {
      appendFieldByte(byte);
    }

    break;
  case CellState::AFTER_QUOTE:
    if (byte == '"') {
      appendFieldByte('"');
      state_ = CellState::QUOTED;
    } else if (isDelimiter) {
      appendDelimitedField();
      state_ = CellState::AT_CELL_START;
    } else {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Delimited text has unexpected data after a closing quote");
    }

    break;
  }
}

void DelimitedTextParser::countRecordByte() {
  if (recordBytes_ >= limits_.maxRecordBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Delimited text record exceeds the configured maxRecordBytes limit");

  ++recordBytes_;
}

void DelimitedTextParser::appendFieldByte(char byte) {
  if (field_.size() >= limits_.maxFieldBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Delimited text field exceeds the configured maxFieldBytes limit");

  field_.push_back(byte);
}

void DelimitedTextParser::appendField() {
  if (cells_.size() >= limits_.maxColumns)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Delimited text record exceeds the configured maxColumns limit");

  cells_.push_back(std::move(field_));
  field_.clear();
}

void DelimitedTextParser::appendDelimitedField() {
  appendField();

  if (cells_.size() >= limits_.maxColumns)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Delimited text record exceeds the configured maxColumns limit");
}

void DelimitedTextParser::terminateRecord() {
  if (!recordStarted_) {
    cells_.emplace_back();
    emitRecord();

    return;
  }

  appendField();
  emitRecord();
}

void DelimitedTextParser::emitRecord() {
  DelimitedTextRecord record = std::move(cells_);
  cells_.clear();
  field_.clear();
  state_ = CellState::AT_CELL_START;
  recordStarted_ = false;
  recordBytes_ = 0;
  sink_(std::move(record));
}
} // namespace reader
