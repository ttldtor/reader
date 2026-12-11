// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <reader/library.hpp>

namespace reader {
// Keeps exactly the identity rendered by a catalogue widget. New worker data must
// not authorize input against coordinates/text prepared from a different page.
class CatalogueFrame {
public:
  void prepare(std::uint64_t book, bool remote, std::uint64_t revision, std::shared_ptr<const LibraryPage> page,
               std::size_t selection = 0) {
    book_ = book;
    remote_ = remote;
    revision_ = revision;
    page_ = std::move(page);
    prepared_ = true;
    selection_ = selection;
  }

  bool accepts(std::uint64_t book, bool remote, std::uint64_t revision, bool busy,
               const std::shared_ptr<const LibraryPage> &page) const noexcept {
    return prepared_ && book_ == book && remote_ == remote && (remote ? revision_ == revision && !busy : page_ == page);
  }

  bool acceptsSelection(std::uint64_t book, bool remote, std::uint64_t revision, bool busy,
                        const std::shared_ptr<const LibraryPage> &page, std::size_t selection) const noexcept {
    return selection_ == selection && accepts(book, remote, revision, busy, page);
  }

private:
  std::shared_ptr<const LibraryPage> page_;
  std::uint64_t book_{}, revision_{};
  std::size_t selection_{};
  bool remote_{}, prepared_{};
};
} // namespace reader
