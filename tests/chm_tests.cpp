// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "chm_book_fixture.hpp"
#include "internal.hpp"

#include <fstream>
#include <functional>
#include <iostream>

namespace {
using namespace reader;
using reader::formats::Bytes;
using Member = std::pair<std::string, Bytes>;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

Bytes text(std::string_view value) {
  return Bytes(value.begin(), value.end());
}

Bytes book(std::vector<Member> members, std::uint32_t language = 0x419) {
  Bytes content;
  std::vector<reader::formats::chm::Entry> entries;

  for (const auto &[name, bytes] : members) {
    entries.push_back({"/" + name, 0, content.size(), bytes.size()});
    content.insert(content.end(), bytes.begin(), bytes.end());
  }

  auto result = bookfixture::make(std::move(entries), std::move(content));

  bookfixture::put32(result.bytes, 20, language);

  return std::move(result.bytes);
}

Bytes system(std::string_view contents = "Contents.hhc", std::string_view topic = "Index.html",
             std::string_view title = "Original CHM") {
  Bytes result(4);

  bookfixture::put32(result, 0, 3);

  const auto add = [&](std::uint16_t type, std::string_view value) {
    const auto pos = result.size();

    result.resize(pos + 4);
    bookfixture::put16(result, pos, type);
    bookfixture::put16(result, pos + 2, static_cast<std::uint16_t>(value.size() + 1));
    result.insert(result.end(), value.begin(), value.end());
    result.push_back(0);
  };

  add(0, contents);
  add(2, topic);
  add(3, title);

  return result;
}

std::string plain(const Document &document) {
  std::string value;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        value += span.text;
      }

      value += '\n';
    }
  }

  return value;
}

void rejects(const std::function<void()> &operation, ErrorCode expected) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == expected, error.what());

    return;
  }

  throw std::runtime_error("Expected CHM book rejection");
}

std::vector<Member> originalMembers() {
  constexpr std::string_view CONTENTS =
    "<meta charset=utf-8><ul><li><object type=text/sitemap><param name=Name value=Folder></object><ul>"
    "<li><object type=text/sitemap><param name=Name value='Chapter one'><param name=Local "
    "value='dir/CH1.htm#target'></object>"
    "<li><object type=text/sitemap><param name=Name value='Same chapter again'><param name=Local "
    "value='DIR/ch1.HTM#literal%20id'></object></ul></ul>";
  constexpr std::string_view INDEX =
    "<meta charset=utf-8><h1 id=back>Welcome</h1><p>Оригинал 🙂</p>"
    "<p><a href='ms-its:ORIGINAL.CHM::/DIR/CH1.HTM#literal%20id'>jump</a> "
    "<a href='mk:@MSITStore:C:\\cache\\original.chm::/dir/ch1.htm#target'>same book</a> "
    "<a href='ms-its:other.chm::/dir/ch1.htm#target'>other book</a> "
    "<a href='https://example.com/'>remote</a><a href='../../escape.htm'>escape</a></p>";
  constexpr std::string_view CHAPTER =
    "<meta charset=utf-8><link rel=stylesheet href='../ASSETS/CODE.CSS'>"
    "<h2 id=target>Chapter body</h2><p id='literal%20id'>Literal percent anchor</p>"
    "<p><a href='../INDEX.HTML#back'>return</a><a href='../Notes.html#n1'>note</a></p>"
    "<pre><code class=language-cpp>auto original = 42;</code></pre>"
    "<p class=mono>  publisher code\n  second line</p>"
    "<img src='../IMG/PIC.PNG' alt='original picture'><img src='../img/pic.png' alt='repeated picture'>"
    "<img src='https://example.com/no.png' alt='remote image'><img src='../shape.svg' alt='vector image'>";

  return {
    {"#SYSTEM", system()},
    {"Contents.hhc", text(CONTENTS)},
    {"Index.html", text(INDEX)},
    {"dir/Ch1.htm", text(CHAPTER)},
    {"Notes.html", text("<meta charset=utf-8><p id=n1>Unlinked notes body</p><a href='Index.html#back'>back</a>")},
    {"assets/code.css", text("p.mono {font-family:monospace; white-space:pre}")},
    {"img/pic.png", {0x89, 'P', 'N', 'G', 13, 10, 26, 10}},
    {"shape.svg", text("<svg><text>not a raster</text></svg>")}};
}

void originalOwningBook() {
  Document document;

  {
    auto bytes = book(originalMembers());
    const std::filesystem::path source = "C:/original.chm";

    document = reader::formats::loadChm(source, bytes, {});
    bytes.assign(bytes.size(), 0);
    bytes.clear();
    bytes.shrink_to_fit();
  }

  const auto value = plain(document);

  check(document.title == "Original CHM" && document.source.filename() == "original.chm",
        "CHM metadata ownership failed");
  check(value.find("Оригинал 🙂") != std::string::npos && value.find("Unlinked notes body") != std::string::npos,
        "CHM topic encoding or fallback spine missing");
  check(value.find("Chapter body") == value.rfind("Chapter body"), "CHM topic loaded more than once");
  check(document.contents.size() == 3 && document.contents[0].title == "Folder" && document.contents[1].depth == 1 &&
          document.contents[0].target == "dir/Ch1.htm#target",
        "Author CHM contents hierarchy missing");
  check(document.resources.size() == 1 && document.resources.at("/img/pic.png").bytes.size() == 8,
        "CHM image resolution, deduplication or ownership failed");

  bool percent{};
  bool same{};
  bool back{};
  bool code{};
  bool styled{};

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        percent |= span.text.find("jump") != std::string::npos && span.link == "dir/Ch1.htm#literal%20id";
        same |= span.text.find("same book") != std::string::npos && span.link == "dir/Ch1.htm#target";
        back |= span.text.find("return") != std::string::npos && span.link == "Index.html#back";
        code |= span.code && span.text.find("auto original") != std::string::npos;
        styled |=
          paragraph->preformatted && paragraph->codeGroup != 0 && span.text.find("publisher code") != std::string::npos;

        if (span.text.find("other book") != std::string::npos || span.text.find("remote") != std::string::npos ||
            span.text.find("escape") != std::string::npos) {
          check(span.link.empty(), "CHM external/escaping URI became navigable");
        }
      }
    }
  }

  check(percent, "CHM percent-ID target missing");
  check(same, "CHM same-file protocol target missing");
  check(back, "CHM relative return target missing");
  check(code, "CHM semantic code missing");
  check(styled, "CHM publisher CSS code missing");
}

void encodingsAndOptionalMetadata() {
  auto cp1251 = text("<html><p>");
  const Bytes cyrillic = {0xcf, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2};

  cp1251.insert(cp1251.end(), cyrillic.begin(), cyrillic.end());

  const auto suffix = text("</p></html>");

  cp1251.insert(cp1251.end(), suffix.begin(), suffix.end());

  auto bytes = book({{"a.htm", cp1251}, {"#SYSTEM", {1, 0, 0, 0, 3, 0, 255, 255}}});
  auto document = reader::formats::loadChm("C:/fallback.chm", bytes, {});

  check(plain(document) == "Привет\n" && document.title == "fallback", "CHM LCID fallback or optional metadata failed");

  const auto western = text("<meta http-equiv=Content-Type content='text/html; charset=windows-1252'><p>caf\xe9</p>");

  bytes = book({{"a.html", western}}, 0x419);
  document = reader::formats::loadChm("western.chm", bytes, {});
  check(plain(document) == "café\n", "CHM explicit page charset must override LCID");

  const auto invalid = text("<meta charset=shift_jis><p>Known unsupported encoding</p>");

  bytes = book({{"a.html", invalid}});
  rejects(
    [&] {
      reader::formats::loadChm("bad.chm", bytes, {});
    },
    ErrorCode::UNSUPPORTED_FORMAT);

  bytes = book({{"Contents.hhc", invalid}, {"a.html", text("<meta charset=utf-8><h1>Fallback heading</h1>")}});
  document = reader::formats::loadChm("optional.chm", bytes, {});
  check(document.contents.size() == 1 && document.contents[0].title == "Fallback heading",
        "Unusable optional HHC blocked reading");
}

void aggregateRetainedBudget() {
  const auto target = "target-" + std::string(80, 'a') + ".html";
  std::string markup = "<meta charset=utf-8><p><a href='" + target + "'>";

  for (unsigned index = 0; index < 15; ++index) {
    markup += "<b>x</b><i>y</i>";
  }

  markup += "</a></p><img src='picture.png' alt='original budget image'>";

  Bytes picture(2500);
  constexpr std::array<std::uint8_t, 8> PNG_SIGNATURE = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};

  std::copy(PNG_SIGNATURE.begin(), PNG_SIGNATURE.end(), picture.begin());

  const auto bytes =
    book({{"start.html", text(markup)}, {target, text("<meta charset=utf-8><p>target</p>")}, {"picture.png", picture}});
  Limits limits;

  limits.maxExpandedBytes = 5000;
  rejects(
    [&] {
      reader::formats::loadChm("budget.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits.maxExpandedBytes = 10000;

  const auto document = reader::formats::loadChm("budget.chm", bytes, limits);

  check(document.resources.size() == 1 && document.resources.at("/picture.png").bytes.size() == picture.size(),
        "Aggregate CHM admission rejected the sufficient budget or lost image ownership");
}

void limitsAndNoTopics() {
  auto bytes = book(originalMembers());
  Limits limits;

  limits.maxChmWorkUnits = 0;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxChmEntries = 1;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxChmIndexBytes = 0;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxExpandedBytes = 200;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxImageBytes = 7;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxTextParagraphBytes = 3;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);
  limits = {};
  limits.maxBlocks = 1;
  rejects(
    [&] {
      reader::formats::loadChm("original.chm", bytes, limits);
    },
    ErrorCode::LIMIT_EXCEEDED);

  bytes = book({{"nothing.txt", text("No HTML topics")}});
  rejects(
    [&] {
      reader::formats::loadChm("nothing.chm", bytes, {});
    },
    ErrorCode::UNSUPPORTED_FORMAT);
}

void genuine(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  Bytes bytes((std::istreambuf_iterator<char>(input)), {});
  const auto document = reader::formats::loadChm(path, bytes, {});

  check(!document.blocks.empty() && plain(document).size() > 1000, "Genuine CHM has no useful native text");
  std::cout << path.filename().string() << " blocks=" << document.blocks.size()
            << " contents=" << document.contents.size() << " resources=" << document.resources.size()
            << " text=" << plain(document).size() << '\n';
}
} // namespace

int main(int argc, char **argv) {
  try {
    originalOwningBook();
    encodingsAndOptionalMetadata();
    aggregateRetainedBudget();
    limitsAndNoTopics();

    for (int index = 1; index < argc; ++index) {
      genuine(argv[index]);
    }

    std::cout << "CHM book tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
