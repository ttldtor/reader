// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"

#include <string_view>
#include <unordered_map>

namespace reader::formats {
// Synchronous local-document context. Owns limits/root/cache; no handle escapes.
class LocalSource {
public:
  LocalSource(const std::filesystem::path &source, const Limits &limits);
  void reserveContent(std::size_t bytes);
  std::string stylesheet(std::string_view uri);
  void resolveImages(Document &document);

private:
  std::filesystem::path resolve(std::string_view uri) const;
  std::vector<std::uint8_t> read(const std::filesystem::path &path, std::size_t maximum);
  void chargeAsset(std::size_t bytes);

  std::filesystem::path root;
  Limits limits;
  std::size_t contentBytes{};
  std::size_t assetBytes{};
  std::size_t styleBytes{};
  std::unordered_map<std::string, std::string> styles;
};
} // namespace reader::formats
