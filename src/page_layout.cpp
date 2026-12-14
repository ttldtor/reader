// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "state_file.hpp"
#include <reader/document.hpp>
#include <reader/page_layout.hpp>
#include <reader/position.hpp>

#include <fstream>
#include <new>
#include <pugixml.hpp>
#include <string>
#include <system_error>
#include <utility>

namespace reader {
namespace {
constexpr std::size_t MAX_LAYOUT_PREFERENCE_BYTES = 4096;
constexpr auto LAYOUT_FILE = "layout-selection.xml";

[[noreturn]] void invalidLayoutPreference() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid reading layout preference");
}

bool whitespace(std::string_view text) {
  return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}
} // namespace

std::string_view pageLayoutName(PageLayout layout) noexcept {
  switch (layout) {
  case PageLayout::ONE_PAGE:
    return "one-page";
  case PageLayout::TWO_PAGES:
    return "two-pages";
  }

  return {};
}

std::optional<PageLayout> parsePageLayout(std::string_view name) noexcept {
  if (name == "one-page") {
    return PageLayout::ONE_PAGE;
  }

  if (name == "two-pages") {
    return PageLayout::TWO_PAGES;
  }

  return std::nullopt;
}

PageLayoutPreferenceStore::PageLayoutPreferenceStore(std::filesystem::path directory)
    : directory_(PositionStore(std::move(directory)).directory()) {
}

std::optional<PageLayout> PageLayoutPreferenceStore::load() const {
  const auto path = directory_ / LAYOUT_FILE;
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return std::nullopt;
  }

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect reading layout preference");
  }

  if (size > MAX_LAYOUT_PREFERENCE_BYTES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Reading layout preference exceeds its byte limit");
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open reading layout preference");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(data.size()));

  if (input.bad() || input.gcount() != static_cast<std::streamsize>(data.size()) ||
      input.peek() != std::char_traits<char>::eof() || input.bad()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot read reading layout preference");
  }

  pugi::xml_document xml;
  const auto parsed =
    xml.load_buffer(data.data(), data.size(), pugi::parse_default | pugi::parse_fragment | pugi::parse_ws_pcdata);

  if (parsed.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsed) {
    invalidLayoutPreference();
  }

  pugi::xml_node root;

  for (const auto node : xml.children()) {
    if (node.type() == pugi::node_pcdata && whitespace(node.value())) {
      continue;
    }

    if (node.type() != pugi::node_element || root || std::string_view(node.name()) != "reading-layout") {
      invalidLayoutPreference();
    }

    root = node;
  }

  if (!root || std::string_view(root.attribute("version").value()) != "1") {
    invalidLayoutPreference();
  }

  for (const auto node : root.children()) {
    if (node.type() != pugi::node_pcdata || !whitespace(node.value())) {
      invalidLayoutPreference();
    }
  }

  unsigned versions{}, modes{};

  for (const auto attribute : root.attributes()) {
    const std::string_view name = attribute.name();

    if (name == "version") {
      ++versions;
    } else if (name == "mode") {
      ++modes;
    } else {
      invalidLayoutPreference();
    }
  }

  const auto layout = parsePageLayout(root.attribute("mode").value());

  if (versions != 1 || modes != 1 || !layout) {
    invalidLayoutPreference();
  }

  return layout;
}

void PageLayoutPreferenceStore::save(PageLayout layout) const {
  const auto name = pageLayoutName(layout);

  if (name.empty()) {
    invalidLayoutPreference();
  }

  const auto data = "<reading-layout version=\"1\" mode=\"" + std::string(name) + "\"/>";
  std::error_code error;

  std::filesystem::create_directories(directory_, error);

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot create reading layout preference directory");
  }

  detail::atomicWrite(directory_ / LAYOUT_FILE, data,
                      {"Cannot create temporary layout preference", "Cannot allocate temporary layout preference",
                       "Cannot write or replace layout preference"});
}
} // namespace reader
