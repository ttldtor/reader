// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include "reader/image.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
using namespace reader;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct Workspace {
  std::filesystem::path path;

  Workspace() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();

    path = std::filesystem::temp_directory_path() / ("reader-local-test-" + std::to_string(stamp));

    check(std::filesystem::create_directory(path), "Private test directory already exists");
    std::filesystem::create_directory(path / "book");
  }

  ~Workspace() {
    std::error_code error;

    std::filesystem::remove_all(path, error);
  }
};

void write(const std::filesystem::path &path, std::string_view text) {
  std::ofstream out(path, std::ios::binary);

  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  check(bool(out), "Cannot write original fixture");
}

template <typename F> void rejects(F operation, ErrorCode code) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == code, "Unexpected local-document error category");

    return;
  }

  throw std::runtime_error("Unsafe/oversized local document was accepted");
}

void markdown(const Workspace &work) {
  const auto source = work.path / "book" / "original.MARKDOWN";
  const auto picture = work.path / "book" / "picture.png";

  std::filesystem::copy_file(std::filesystem::path(READER_SOURCE_DIR) / "samples/format-picture.png", picture);
  write(source, "# Local\n\n![one](picture.png)\n\n![two](./picture.png)\n\n"
                "![remote](https://example.invalid/never-fetch.png)\n\n[back](#local)\n");

  auto book = loadBook(source);

  check(book.format == BookFormat::MARKDOWN && book.resources.size() == 1, "Markdown dispatch/deduplication");
  check(book.contents.size() == 1 && book.anchors.contains(book.contents.front().target), "Markdown contents");
  check(book.anchors.contains("#local"), "Markdown fragment alias");

  std::size_t images{};
  bool remote{}, linked{};

  for (const auto &block : book.blocks) {
    if (const auto *image = std::get_if<ImageBlock>(&block)) {
      ++images;
      check(book.resources.contains(image->resource), "Unresolved local image");
    } else {
      for (const auto &span : std::get<Paragraph>(block).spans) {
        remote = remote || span.text.find("remote") != std::string::npos;
        linked = linked || !span.link.empty();
      }
    }
  }

  check(images == 2 && remote && linked, "Local images, remote alternative and fragment navigation");

  auto owned = std::make_shared<const Document>(std::move(book));
  ImageStore store(owned);
  const auto image = store.decode(owned->resources.begin()->first);
  const auto sixel = encodeSixel(*image);

  check(!sixel.empty() && sixel.starts_with("\x1bP") && sixel.ends_with("\x1b\\"), "Markdown SIXEL pipeline");

  Limits limits;

  limits.maxImageBytes = 1;
  rejects(
    [&] {
      loadBook(source, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  write(source, "![missing](absent.png)\n");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::IO_ERROR);
  write(source, "![escape](../outside.png)\n");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::INVALID_DOCUMENT);
  write(source, "![escape](%2e%2e/outside.png)\n");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::INVALID_DOCUMENT);
  write(source, "![absolute](/outside.png)\n");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::INVALID_DOCUMENT);
  write(source, "![bad](%ZZ.png)\n");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::INVALID_DOCUMENT);

  const auto escape = work.path / "outside.png";

  std::filesystem::copy_file(picture, escape);

  std::error_code error;

  std::filesystem::create_symlink(escape, work.path / "book" / "link.png", error);

  if (!error) {
    write(source, "![link](link.png)\n");
    rejects(
      [&] {
        loadBook(source);
      },
      ErrorCode::INVALID_DOCUMENT);
  } else {
    std::cout << "Symlink fixture unavailable: " << error.message() << '\n';
  }

  write(source, "![picture](picture.png)\n");
  const auto inputBytes = std::filesystem::file_size(source);
  const auto imageBytes = std::filesystem::file_size(picture);
  const auto single = loadBook(source);
  const auto &resolvedImage = std::get<ImageBlock>(single.blocks.front());
  const auto contentBytes =
    std::max(static_cast<std::size_t>(inputBytes), resolvedImage.resource.size() + resolvedImage.alternative.size());

  limits = {};
  limits.maxExpandedBytes = static_cast<std::size_t>(contentBytes + imageBytes - 1);
  rejects(
    [&] {
      loadBook(source, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxExpandedBytes = static_cast<std::size_t>(contentBytes + imageBytes);
  check(loadBook(source, limits).resources.size() == 1, "Exact aggregate source/image budget");

  std::filesystem::copy_file(picture, work.path / "book" / "a.png");
  std::string repeated;

  for (unsigned index = 0; index < 32; ++index)
    repeated += "![](a.png)\n\n";

  write(source, repeated);
  const auto repeatedBook = loadBook(source);
  std::size_t identifiers{};

  for (const auto &block : repeatedBook.blocks) {
    if (const auto *entry = std::get_if<ImageBlock>(&block))
      identifiers += entry->resource.size();
  }

  check(identifiers > repeated.size(), "Short repeated image fixture must grow resolved identifiers");
  limits.maxExpandedBytes = identifiers + static_cast<std::size_t>(imageBytes) - 1;
  rejects(
    [&] {
      loadBook(source, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxExpandedBytes += 1;
  check(loadBook(source, limits).resources.size() == 1, "Final image identifiers admitted before payloads");

  LoadOptions options;

  options.textEncoding = TextEncoding::WINDOWS_1251;
  write(source, std::string("# ") + "\xcf\xf0\xe8\xe2\xe5\xf2\n");
  check(!loadBook(source, {}, options).contents.empty(), "Markdown explicit decoding");
  rejects(
    [&] {
      loadBook(source);
    },
    ErrorCode::INVALID_DOCUMENT);
}

std::string textOf(const Document &document) {
  std::string result;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans)
        result += span.text;
    }
  }

  return result;
}

void markup(const Workspace &work) {
  const auto html = work.path / "book" / "local.HTML";
  const auto xhtml = work.path / "book" / "local.XHTML";
  const auto css = work.path / "book" / "s.css";

  write(css, ".source { white-space: pre; font-family: monospace; }");
  const std::string source = "<html><head><link rel='stylesheet' href='s.css'/></head><body>"
                             "<h1 id='opening'>Original heading</h1><p>Ordinary <code>inline</code> prose.</p>"
                             "<div class='source'>  int value = 1;\n  return value;</div>"
                             "<p>Normal after source.</p><p><a href='#note'>Note</a> "
                             "<a href='../outside.html#never'>Other document</a> "
                             "<a href='https://example.invalid/never-fetch'>Remote link</a></p>"
                             "<img src='picture.png' alt='Original pixels'/><p id='note'>Note target.</p>"
                             "<img src='https://example.invalid/never-fetch.png' alt='Remote alternative'/>"
                             "<script src='../never-read.js'>NEVER_SCRIPT</script></body></html>";

  for (const auto &path : {html, xhtml}) {
    write(path, source);
    const auto book = loadBook(path);

    check(book.format == (path == html ? BookFormat::HTML : BookFormat::XHTML), "Standalone markup dispatch");
    check(book.resources.size() == 1 && book.contents.size() == 1, "Standalone images/heading contents");
    check(textOf(book).find("NEVER_SCRIPT") == std::string::npos, "Scripts must remain inactive and invisible");
    check(textOf(book).find("Remote alternative") != std::string::npos, "Remote image alternative missing");

    bool preserved{}, after{}, note{};
    std::size_t links{};

    for (const auto &block : book.blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        std::string line;

        for (const auto &span : paragraph->spans) {
          line += span.text;

          if (!span.link.empty()) {
            ++links;
            note = note || (span.text == "Note" && book.anchors.contains(span.link));
          }
        }

        preserved = preserved || (paragraph->preformatted && line == "  int value = 1;\n  return value;");
        after = after || (!paragraph->preformatted && line == "Normal after source.");
      }
    }

    check(preserved && after, "Local CSS whitespace must not leak into following prose");
    check(links == 1 && note, "Only same-document fragment links may become active");
  }

  write(html, "<p>Still tolerant<br>HTML &nbsp; text.");
  check(textOf(loadBook(html)).find("tolerant") != std::string::npos, "Standalone tolerant HTML");
  write(xhtml, "<html><body><p>Broken XML</body></html>");
  rejects(
    [&] {
      loadBook(xhtml);
    },
    ErrorCode::INVALID_DOCUMENT);
  write(xhtml, "<html><body><p>A<code/>B &amp;nbsp;</p></body></html>");
  const auto xml = loadBook(xhtml);

  check(textOf(xml) == "AB &nbsp;", "XHTML empty element and once-only entity semantics");

  for (const auto &block : xml.blocks) {
    for (const auto &span : std::get<Paragraph>(block).spans)
      check(!span.code, "Self-closing code must not consume subsequent prose");
  }

  write(xhtml, "<!DOCTYPE html SYSTEM 'https://example.invalid/never-fetch.dtd'>"
               "<h:html xmlns:h='http://www.w3.org/1999/xhtml'><h:body>"
               "<h:p>Prefixed XML &nbsp;</h:p></h:body></h:html>");
  check(textOf(loadBook(xhtml)).starts_with("Prefixed XML"), "Prefixed XHTML/external DTD ignored");
  write(xhtml, "<html><body><p>&unregistered;</p></body></html>");
  rejects(
    [&] {
      loadBook(xhtml);
    },
    ErrorCode::INVALID_DOCUMENT);

  const auto unicode = work.path / "book" / std::filesystem::path(u8"картинка #%.png");

  std::filesystem::copy_file(work.path / "book" / "picture.png", unicode);
  write(html, "<img src='картинка%20%23%25.png'>");
  check(loadBook(html).resources.size() == 1, "UTF8/escaped local resource path");

  for (const auto &uri : {"../outside.png", "%2e%2e/outside.png", "/outside.png", "%ZZ.png"}) {
    write(html, std::string("<img src='") + uri + "'>");
    rejects(
      [&] {
        loadBook(html);
      },
      ErrorCode::INVALID_DOCUMENT);
  }

  write(html, "<link rel='stylesheet' href='../outside.css'><p>Plain</p>");
  rejects(
    [&] {
      loadBook(html);
    },
    ErrorCode::INVALID_DOCUMENT);
  write(html, "<link rel='stylesheet' href='missing.css'><p>Plain</p>");
  rejects(
    [&] {
      loadBook(html);
    },
    ErrorCode::IO_ERROR);

  Limits limits;

  limits.maxStyleBytes = 0;
  check(textOf(loadBook(html, limits)) == "Plain", "Disabled optional CSS does not read missing sheets");
  write(html, "<link rel='stylesheet' href='s.css'><img src='picture.png'>");
  limits = {};
  limits.maxStyleBytes = 1;
  rejects(
    [&] {
      loadBook(html, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  const auto aggregate = std::filesystem::file_size(html) + std::filesystem::file_size(css) +
                         std::filesystem::file_size(work.path / "book" / "picture.png");

  limits = {};
  limits.maxExpandedBytes = static_cast<std::size_t>(aggregate - 1);
  rejects(
    [&] {
      loadBook(html, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxExpandedBytes += 1;
  check(loadBook(html, limits).resources.size() == 1, "Exact source/CSS/image expanded budget");

  write(html, "");
  check(loadBook(html).blocks.size() == 1, "Empty HTML remains a bounded empty document");
  limits = {};
  limits.maxBlocks = 0;
  rejects(
    [&] {
      loadBook(html, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  LoadOptions options;

  options.textEncoding = TextEncoding::WINDOWS_1251;
  write(html, std::string("<p>") + "\xcf\xf0\xe8\xe2\xe5\xf2</p>");
  check(textOf(loadBook(html, {}, options)) == "Привет", "Standalone HTML explicit legacy encoding");
  rejects(
    [&] {
      loadBook(html);
    },
    ErrorCode::INVALID_DOCUMENT);
}
} // namespace

int main() {
  try {
    Workspace work;

    markdown(work);
    markup(work);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
