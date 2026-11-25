// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "office_package.hpp"

#include <algorithm>
#include <iostream>
#include <type_traits>

namespace {
using namespace reader;
using namespace reader::formats;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

Bytes zip(const std::vector<std::pair<std::string, std::string>> &members) {
  mz_zip_archive archive{};

  check(mz_zip_writer_init_heap(&archive, 0, 0), "Cannot create original ZIP");

  try {
    for (const auto &[name, text] : members)
      check(mz_zip_writer_add_mem(&archive, name.c_str(), text.data(), text.size(), 0), "Cannot add original member");

    void *buffer{};
    std::size_t size{};

    check(mz_zip_writer_finalize_heap_archive(&archive, &buffer, &size), "Cannot finalize original ZIP");

    Bytes result;

    try {
      const auto *bytes = static_cast<const std::uint8_t *>(buffer);

      result.assign(bytes, bytes + size);
    } catch (...) {
      mz_free(buffer);

      throw;
    }

    mz_free(buffer);
    mz_zip_writer_end(&archive);

    return result;
  } catch (...) {
    mz_zip_writer_end(&archive);

    throw;
  }
}

template <typename F> void rejects(F operation, ErrorCode code) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == code, "Unexpected error category");

    return;
  }

  throw std::runtime_error("Invalid or oversized package was accepted");
}

void xmlOwnership() {
  static_assert(!std::is_move_constructible_v<OfficeXml>);
  static_assert(!std::is_copy_constructible_v<ZipArchive>);
  static_assert(!std::is_move_constructible_v<ZipArchive>);

  const std::string source = "<w:r xmlns:w='urn:one' value='plain' w:value='qualified'>"
                             "<w:r xmlns:w='urn:two'><x:r xmlns:x='urn:one'/></w:r>"
                             "<w:t>A &amp;nbsp;</w:t></w:r>";
  std::unique_ptr<OfficeXml> tree;

  {
    OfficePackage package(zip({{"root.xml", source}}), {});

    tree = package.readXml("root.xml");
  }

  const auto root = tree->document.document_element();

  check(tree->is(root, "urn:one", "r"), "Namespace alias");
  check(!tree->is(root.first_child(), "urn:one", "r"), "Rebound namespace must not gain ancestor semantics");
  check(tree->is(root.first_child().first_child(), "urn:one", "r"), "Equivalent namespace alias");
  check(tree->attribute(root, {}, "value") == "plain", "Unprefixed attributes have no default namespace");
  check(tree->attribute(root, "urn:one", "value") == "qualified", "Namespaced attribute");
  check(std::string(root.last_child().text().get()) == "A &nbsp;", "Entity decoded once in owning XML");

  const auto view = tree->attribute(root, "urn:one", "value");
  std::vector<std::unique_ptr<OfficeXml>> retained;

  retained.push_back(std::move(tree));

  for (unsigned index = 0; index < 32; ++index) {
    const std::string small = "<root/>";
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(small.data()), small.size());

    retained.push_back(std::make_unique<OfficeXml>(bytes, Limits{}));
  }

  check(view == "qualified", "Owner handle movement must not invalidate DOM-backed views");
  rejects(
    [] {
      OfficePackage package(zip({{"bad.xml", "<w:r/>"}}), {});

      package.readXml("bad.xml");
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [] {
      OfficePackage package(zip({{"bad.xml", "<root>&custom;</root>"}}), {});

      package.readXml("bad.xml");
    },
    ErrorCode::INVALID_DOCUMENT);
}

void namesAndBounds() {
  auto bytes = zip({{"root.xml", "<root/>"}, {"a.png", "IMAGE"}});
  OfficePackage package(bytes, {});

  check(package.resolve("word/document.xml", "../Pictures/a.png") == "Pictures/a.png", "Relative package URI");
  check(package.resolve("word/document.xml", "/Pictures/a.png") == "Pictures/a.png", "Package-absolute URI");

  for (const auto uri : {"../../outside.png", "https://example.invalid/p.png", "//example.invalid/p.png", "%ZZ.png"})
    rejects(
      [&] {
        package.resolve("word/document.xml", uri);
      },
      ErrorCode::INVALID_DOCUMENT);

  auto first = package.readXml("root.xml");
  auto again = package.readXml("root.xml");

  check(first->is(first->document.document_element(), {}, "root") && again->decodedBytes() == first->decodedBytes(),
        "Repeated XML reads remain independently owning");

  Document document;

  document.blocks.emplace_back(ImageBlock{"a.png", "X"});
  package.finish(document);

  check(document.resources.size() == 1, "Deferred image resolution");
  const auto content = std::get<ImageBlock>(document.blocks.front()).resource.size() + 1;
  const auto exact = content + 5;

  for (const auto maximum : {exact - 1, exact}) {
    Limits limits;

    limits.maxExpandedBytes = maximum;

    OfficePackage limited(bytes, limits);
    Document book;

    limited.readXml("root.xml");
    limited.readXml("root.xml");
    book.blocks.emplace_back(ImageBlock{"a.png", "X"});

    if (maximum == exact)
      limited.finish(book);
    else
      rejects(
        [&] {
          limited.finish(book);
        },
        ErrorCode::LIMIT_EXCEEDED);
  }

  const std::string marker = "IMAGE";
  const auto payload = std::search(bytes.begin(), bytes.end(), marker.begin(), marker.end());

  check(payload != bytes.end(), "Original stored payload not found");
  *payload = 'X';

  OfficePackage corrupt(bytes, {});
  Document invalid;

  invalid.blocks.emplace_back(ImageBlock{"a.png", "X"});
  rejects(
    [&] {
      corrupt.finish(invalid);
    },
    ErrorCode::INVALID_DOCUMENT);

  Limits admissionLimits;

  admissionLimits.maxExpandedBytes = 64;

  OfficePackage admission(bytes, admissionLimits);
  Document tooMuch;

  tooMuch.title.assign(admissionLimits.maxExpandedBytes + 1, 'x');
  tooMuch.blocks.emplace_back(ImageBlock{"a.png", "X"});
  rejects(
    [&] {
      admission.finish(tooMuch);
    },
    ErrorCode::LIMIT_EXCEEDED);

  Limits limitedMembers;

  limitedMembers.maxBlocks = 1;
  rejects(
    [&] {
      OfficePackage limited(zip({{"a", ""}, {"b", ""}}), limitedMembers);
    },
    ErrorCode::LIMIT_EXCEEDED);
  rejects(
    [] {
      ZipArchive invalid(zip({{"../escape", "x"}}), {});
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [] {
      ZipArchive invalid(zip({{"a", "1"}, {"a", "2"}}), {});
    },
    ErrorCode::INVALID_DOCUMENT);
}

void packageMediaType() {
  Limits limits;

  constexpr std::string_view TYPE = "application/test";

  limits.maxExpandedBytes = TYPE.size();

  OfficePackage package(zip({{"mimetype", std::string(TYPE)}}), limits);

  package.expectMimeType(TYPE);
  package.expectMimeType(TYPE);

  Document document;

  package.finish(document);

  try {
    package.expectMimeType(TYPE);
    check(false, "Media type read after final admission");
  } catch (const std::logic_error &) {
  }

  rejects(
    [] {
      OfficePackage wrong(zip({{"mimetype", "bad"}}), {});
      wrong.expectMimeType("type");
    },
    ErrorCode::INVALID_DOCUMENT);
  rejects(
    [] {
      Limits small;
      small.maxExpandedBytes = 3;
      OfficePackage limited(zip({{"mimetype", "type"}}), small);
      limited.expectMimeType("type");
    },
    ErrorCode::LIMIT_EXCEEDED);
}

void writerBounds() {
  Limits limits;

  limits.maxExpandedBytes = 3;

  Document document;
  BlockWriter writer(document, limits, 3);

  writer.text("abc", {});
  writer.flush();
  check(std::get<Paragraph>(document.blocks.front()).spans.front().text == "abc", "Exact retained text budget");
  rejects(
    [&] {
      writer.anchor("x");
    },
    ErrorCode::LIMIT_EXCEEDED);

  const Limits paragraphLimits;
  Document paragraph;
  BlockWriter bounded(paragraph, paragraphLimits, 3);

  bounded.text("ab", {});
  rejects(
    [&] {
      bounded.text(" c", {});
    },
    ErrorCode::LIMIT_EXCEEDED);

  Limits legacyLimits;

  legacyLimits.maxTextParagraphBytes = 1;
  legacyLimits.maxExpandedBytes = 0;

  Document legacy;
  BlockWriter existing(legacy, legacyLimits);

  existing.text("abcd", {});
  existing.flush();
  check(std::get<Paragraph>(legacy.blocks.front()).spans.front().text == "abcd",
        "Existing two-argument writer unchanged");
}
} // namespace

int main() {
  try {
    xmlOwnership();
    namesAndBounds();
    writerBounds();
    packageMediaType();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
