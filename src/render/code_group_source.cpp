// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "code_group_source.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <thread>
#include <utility>

namespace reader::detail {
namespace {
using namespace portals;
constexpr std::size_t PROVIDER_BYTES = 4096;
constexpr std::size_t SESSION_BYTES = 4096;
constexpr std::size_t COPY_CHUNK_BYTES = 8192;
constexpr std::uint64_t CONTENT_REVISION = 1;

DocumentError failure(SourceError error) {
  return {error, {}, {}};
}

bool addLength(std::uint64_t &total, std::uint64_t amount) noexcept {
  if (amount > std::numeric_limits<std::uint64_t>::max() - total)
    return false;

  total += amount;

  return true;
}

std::expected<std::uint64_t, SourceError> paragraphLength(const Paragraph &paragraph, std::stop_token stop) {
  std::uint64_t bytes{};

  for (const auto &span : paragraph.spans) {
    if (stop.stop_requested())
      return std::unexpected(SourceError::CANCELLED);

    if (!addLength(bytes, span.text.size()))
      return std::unexpected(SourceError::POSITION_EXHAUSTED);
  }

  return bytes;
}

/** @brief Worker-local pin and cursor; its credit outlives all retained backing. */
class CodeGroupReadSession final : public ByteDocumentReadSession {
public:
  CodeGroupReadSession(SourceCredit credit, CodeGroupDescriptor descriptor, std::shared_ptr<const Document> document)
      : credit_(std::move(credit)), descriptor_(std::move(descriptor)), document_(std::move(document)),
        worker_(std::this_thread::get_id()), block_(descriptor_.firstBlock()) {
  }

  ByteDocumentMetadata metadata() const noexcept override {
    return {CONTENT_REVISION, descriptor_.extent()};
  }

  std::expected<ByteReadResult, DocumentError> read(const ByteReadCommand &command, std::span<std::byte> destination,
                                                    std::stop_token stop) override {
    if (worker_ != std::this_thread::get_id())
      return std::unexpected(failure(SourceError::WRONG_THREAD));

    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    if (!document_)
      return std::unexpected(failure(SourceError::ALREADY_COMPLETED));

    if (command.dataRevision != CONTENT_REVISION)
      return std::unexpected(failure(SourceError::REVISION_CHANGED));

    if (command.offset > descriptor_.extent())
      return std::unexpected(failure(SourceError::INVALID_ARGUMENT));

    if (command.offset < position_) {
      block_ = descriptor_.firstBlock();
      span_ = inSpan_ = 0;
      position_ = 0;
    }

    const auto sought = seek(command.offset, stop);

    if (!sought)
      return std::unexpected(sought.error());

    std::size_t copied{};

    while (copied < destination.size() && position_ < descriptor_.extent()) {
      const auto part = segment(stop);

      if (!part)
        return std::unexpected(part.error());

      if (part->bytes.empty())
        return std::unexpected(failure(SourceError::INVALID_REPLY));

      const auto amount = std::min({destination.size() - copied, part->bytes.size(), COPY_CHUNK_BYTES});

      std::memcpy(destination.data() + copied, part->bytes.data(), amount);
      advance(*part, amount);
      copied += amount;
    }

    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    return ByteReadResult{copied, position_ == descriptor_.extent()};
  }

  std::expected<void, DocumentError> seal(std::stop_token stop) override {
    if (worker_ != std::this_thread::get_id())
      return std::unexpected(failure(SourceError::WRONG_THREAD));

    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    if (!document_)
      return std::unexpected(failure(SourceError::ALREADY_COMPLETED));

    // The pinned book is immutable; no new filesystem/revision probe exists.
    // Release its potentially large final owner on this worker, even if the
    // caller keeps the sealed, metadata-only batch alive a little longer.
    document_.reset();

    return {};
  }

private:
  struct Segment {
    std::string_view bytes;
    bool separator{};
  };

  std::expected<Segment, DocumentError> segment(std::stop_token stop) {
    while (block_ < descriptor_.endBlock()) {
      if (stop.stop_requested())
        return std::unexpected(failure(SourceError::CANCELLED));

      const auto *paragraph = std::get_if<Paragraph>(&document_->blocks[block_]);

      if (!paragraph || span_ > paragraph->spans.size())
        return std::unexpected(failure(SourceError::INVALID_REPLY));

      if (span_ < paragraph->spans.size()) {
        const auto &text = paragraph->spans[span_].text;

        if (inSpan_ > text.size())
          return std::unexpected(failure(SourceError::INVALID_REPLY));

        if (inSpan_ != text.size())
          return Segment{std::string_view(text).substr(inSpan_), false};

        ++span_;
        inSpan_ = 0;
      } else if (block_ + 1 < descriptor_.endBlock()) {
        return Segment{"\n", true};
      } else {
        break;
      }
    }

    return Segment{};
  }

  void advance(const Segment &part, std::size_t amount) noexcept {
    position_ += amount;

    if (part.separator) {
      ++block_;
      span_ = inSpan_ = 0;
    } else {
      inSpan_ += amount;
    }
  }

  std::expected<void, DocumentError> seek(std::uint64_t target, std::stop_token stop) {
    while (position_ < target) {
      const auto part = segment(stop);

      if (!part)
        return std::unexpected(part.error());

      if (part->bytes.empty())
        return std::unexpected(failure(SourceError::INVALID_REPLY));

      const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(target - position_, part->bytes.size()));

      advance(*part, amount);
    }

    return {};
  }

  SourceCredit credit_;
  CodeGroupDescriptor descriptor_;
  std::shared_ptr<const Document> document_;
  std::thread::id worker_;
  std::size_t block_{};
  std::size_t span_{};
  std::size_t inSpan_{};
  std::uint64_t position_{};
};
} // namespace

/** @brief Fixed metadata adapter; only worker sessions retain the weak book strongly. */
class CodeGroupProvider final : public portals::ByteDocumentProvider {
public:
  CodeGroupProvider(portals::SourceCredit credit, CodeGroupDescriptor descriptor,
                    std::shared_ptr<portals::SourceBudget> root)
      : credit_(std::move(credit)), descriptor_(std::move(descriptor)), root_(std::move(root)) {
  }

  portals::ByteDocumentCapabilities capabilities() const noexcept override {
    return {.seekable = true, .immutable = true, .readSessions = true, .independentReadSessions = true};
  }

  std::expected<portals::ByteDocumentMetadata, portals::DocumentError> metadata(std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(failure(portals::SourceError::CANCELLED));

    if (descriptor_.document_.expired())
      return std::unexpected(failure(portals::SourceError::CLOSED));

    return portals::ByteDocumentMetadata{CONTENT_REVISION, descriptor_.extent()};
  }

  std::expected<portals::ByteReadResult, portals::DocumentError>
  read(const portals::ByteReadCommand &command, std::span<std::byte> destination, std::stop_token stop) override {
    auto session = openReadSession(stop);

    if (!session)
      return std::unexpected(session.error());

    const auto result = (*session)->read(command, destination, stop);

    if (!result)
      return std::unexpected(result.error());

    const auto sealed = (*session)->seal(stop);

    if (!sealed)
      return std::unexpected(sealed.error());

    return *result;
  }

  std::expected<std::unique_ptr<portals::ByteDocumentReadSession>, portals::DocumentError>
  openReadSession(std::stop_token stop) override {
    if (stop.stop_requested())
      return std::unexpected(failure(portals::SourceError::CANCELLED));

    const portals::SourceBudgetUsage usage{SESSION_BYTES, 0, 0, 0};
    auto credit = root_->reserve(usage);

    if (!credit) {
      auto error = failure(credit.error());

      error.budgetDemand = usage;

      return std::unexpected(error);
    }

    auto document = descriptor_.document_.lock();

    if (!document)
      return std::unexpected(failure(portals::SourceError::CLOSED));

    if (document.get() != descriptor_.identity_)
      return std::unexpected(failure(portals::SourceError::STALE_SOURCE));

    try {
      return std::unique_ptr<portals::ByteDocumentReadSession>(
        new CodeGroupReadSession(std::move(*credit), descriptor_, std::move(document)));
    } catch (const std::bad_alloc &) {
      return std::unexpected(failure(portals::SourceError::NO_MEMORY));
    }
  }

private:
  portals::SourceCredit credit_;
  CodeGroupDescriptor descriptor_;
  std::shared_ptr<portals::SourceBudget> root_;
};

CodeGroupDescriptor::CodeGroupDescriptor(std::weak_ptr<const Document> document, const Document *identity,
                                         std::size_t first, std::size_t end, std::uint64_t bytes, std::size_t group,
                                         const portals::CodeLanguageProfile *profile) noexcept
    : document_(std::move(document)), identity_(identity), first_(first), end_(end), bytes_(bytes), group_(group),
      profile_(profile) {
}

std::size_t CodeGroupDescriptor::firstBlock() const noexcept {
  return first_;
}

std::size_t CodeGroupDescriptor::endBlock() const noexcept {
  return end_;
}

std::uint64_t CodeGroupDescriptor::extent() const noexcept {
  return bytes_;
}

std::size_t CodeGroupDescriptor::group() const noexcept {
  return group_;
}

const portals::CodeLanguageProfile *CodeGroupDescriptor::profile() const noexcept {
  return profile_;
}

std::expected<CodeGroupDescriptor, portals::SourceError>
describeCodeGroup(std::shared_ptr<const Document> document, std::size_t seedBlock, std::stop_token stop) {
  using portals::SourceError;

  if (stop.stop_requested())
    return std::unexpected(SourceError::CANCELLED);

  if (!document || seedBlock >= document->blocks.size())
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  const auto *seed = std::get_if<Paragraph>(&document->blocks[seedBlock]);

  if (!seed || (!seed->codeGroup && !seed->preformatted))
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  auto first = seedBlock;
  auto end = seedBlock + 1;
  const auto belongs = [&](std::size_t block) {
    const auto *paragraph = std::get_if<Paragraph>(&document->blocks[block]);

    return paragraph && paragraph->codeGroup == seed->codeGroup;
  };

  if (seed->codeGroup) {
    while (first && belongs(first - 1)) {
      if (stop.stop_requested())
        return std::unexpected(SourceError::CANCELLED);

      --first;
    }

    while (end < document->blocks.size() && belongs(end)) {
      if (stop.stop_requested())
        return std::unexpected(SourceError::CANCELLED);

      ++end;
    }
  }

  std::uint64_t extent{};

  for (auto block = first; block < end; ++block) {
    const auto &paragraph = std::get<Paragraph>(document->blocks[block]);
    const auto length = paragraphLength(paragraph, stop);

    if (!length)
      return std::unexpected(length.error());

    if ((block != first && !addLength(extent, 1)) || !addLength(extent, *length))
      return std::unexpected(SourceError::POSITION_EXHAUSTED);
  }

  return CodeGroupDescriptor(document, document.get(), first, end, extent, seed->codeGroup, seed->codeProfile);
}

std::expected<std::uint64_t, portals::SourceError> CodeGroupDescriptor::offset(const Document &document,
                                                                               std::size_t block,
                                                                               std::uint64_t paragraphByte,
                                                                               std::stop_token stop) const {
  using portals::SourceError;

  if (stop.stop_requested())
    return std::unexpected(SourceError::CANCELLED);

  if (document_.expired())
    return std::unexpected(SourceError::CLOSED);

  if (&document != identity_)
    return std::unexpected(SourceError::STALE_SOURCE);

  if (block < first_ || block >= end_)
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  std::uint64_t offset{};

  for (auto at = first_; at <= block; ++at) {
    const auto length = paragraphLength(std::get<Paragraph>(document.blocks[at]), stop);

    if (!length)
      return std::unexpected(length.error());

    if (at == block) {
      if (paragraphByte > *length)
        return std::unexpected(SourceError::INVALID_ARGUMENT);

      if (!addLength(offset, paragraphByte))
        return std::unexpected(SourceError::POSITION_EXHAUSTED);

      return offset;
    }

    if (!addLength(offset, *length) || !addLength(offset, 1))
      return std::unexpected(SourceError::POSITION_EXHAUSTED);
  }

  return std::unexpected(SourceError::INVALID_REPLY);
}

CodeGroupSource::CodeGroupSource(std::shared_ptr<portals::ByteDocumentSource> source) noexcept
    : source_(std::move(source)) {
}

std::expected<CodeGroupSource, portals::DocumentError>
CodeGroupSource::create(CodeGroupDescriptor descriptor, std::shared_ptr<portals::SourceBudget> budget,
                        portals::DocumentSourceOptions options) {
  if (!budget)
    return std::unexpected(failure(portals::SourceError::INVALID_ARGUMENT));

  const portals::SourceBudgetUsage usage{PROVIDER_BYTES, 0, 0, 0};
  auto credit = budget->reserve(usage);

  if (!credit) {
    auto error = failure(credit.error());

    error.budgetDemand = usage;

    return std::unexpected(error);
  }

  try {
    static_assert(sizeof(CodeGroupProvider) < PROVIDER_BYTES / 2);
    static_assert(sizeof(CodeGroupReadSession) < SESSION_BYTES / 2);

    auto provider = std::make_shared<CodeGroupProvider>(std::move(*credit), std::move(descriptor), budget);
    auto source = portals::ByteDocumentSource::create(std::move(provider), std::move(budget), options);

    if (!source)
      return std::unexpected(source.error());

    return CodeGroupSource(std::move(*source));
  } catch (const std::bad_alloc &) {
    return std::unexpected(failure(portals::SourceError::NO_MEMORY));
  }
}

std::shared_ptr<portals::ByteDocumentSource> CodeGroupSource::source() const noexcept {
  return source_;
}
} // namespace reader::detail
