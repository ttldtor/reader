// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "code_styles.hpp"
#include "internal.hpp"

#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace reader;
using namespace reader::formats;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void limit(const std::function<void()> &operation) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED, "Wrong shared-budget failure");
    return;
  }
  throw std::runtime_error("Shared work budget was not enforced");
}

void writerContracts() {
  Limits limits;
  Document document;
  BlockWriter writer(document, limits, limits.maxTextParagraphBytes);
  Span normal;
  Span bold;
  bold.bold = true;
  writer.text("  a \t", normal);
  writer.text("\nb ", bold);
  writer.text(" c", bold);
  writer.flush();
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(0));
  check(paragraph.spans.size() == 2 && paragraph.spans[0].text == "a" && paragraph.spans[1].text == " b c" &&
          paragraph.spans[1].bold,
        "Style merging or cross-call whitespace changed");

  Document linked;
  const std::string text(16384, 'x');
  Span style;
  style.link = std::string(4096, 't');
  std::size_t work = 65536;
  BlockWriter linear(linked, limits, limits.maxTextParagraphBytes, &work);
  linear.text(text, style);
  linear.text(text, style);
  linear.flush();
  const auto &result = std::get<Paragraph>(linked.blocks.at(0));
  check(result.spans.size() == 1 && result.spans[0].text == text + text && result.spans[0].link == style.link,
        "Long linked text was split or copied incorrectly");
  check(work > 0, "Link comparison work grew with every text byte");

  work = 0;
  limit([&] {
    linear.text("x", style);
  });
}

void sharedOutputAdmission() {
  Limits limits;
  Document firstDocument;
  Document secondDocument;
  std::size_t remaining = 7;
  BlockWriter first(firstDocument, limits, limits.maxTextParagraphBytes, nullptr, &remaining);
  BlockWriter second(secondDocument, limits, limits.maxTextParagraphBytes, nullptr, &remaining);
  first.text("abcd", {});
  second.text("xyz", {});
  check(remaining == 0, "Writers did not share output admission");
  limit([&] {
    first.text("e", {});
  });
  first.flush();
  second.flush();
  check(std::get<Paragraph>(firstDocument.blocks.at(0)).spans[0].text == "abcd" &&
          std::get<Paragraph>(secondDocument.blocks.at(0)).spans[0].text == "xyz" && remaining == 0,
        "Rejected output mutated already admitted text or wrapped the shared counter");
}

void sharedStyleWork() {
  std::size_t work = 100000;
  CodeStyleLimits limits;
  limits.sharedWorkRemaining = &work;
  const auto before = work;
  CodeStyles first(limits);
  first.append("p { white-space: pre; }");
  const auto consumed = before - work;
  check(consumed > 0, "CSS did not charge shared work");
  work = consumed - 1;
  CodeStyles second(limits);
  limit([&] {
    second.append("p { white-space: pre; }");
  });
}

void canonicalLinks() {
  Limits limits;
  Document document;
  BlockWriter writer(document, limits);
  MarkupOptions options;
  options.maxStyleSheets = 0;
  unsigned calls{};
  options.link = [&](std::string_view uri) {
    ++calls;
    check(uri == "ms-its:own.chm::/chapter.html#note", "Resolver received altered authored URI");
    return std::string("chapter.html#note");
  };
  const std::string html = "<p><a href='ms-its:own.chm::/chapter.html#note'>open <b>bold</b></a></p>";
  const auto append = [&](BlockWriter &output) {
    appendHtml(
      std::span(reinterpret_cast<const std::uint8_t *>(html.data()), html.size()), output,
      [](std::string_view) {
        return std::string{};
      },
      "index.html", options);
  };
  append(writer);
  writer.flush();
  check(calls == 1, "Canonical link resolver was not called once per authored link");
  for (const auto &span : std::get<Paragraph>(document.blocks.at(0)).spans) {
    check(span.link == "chapter.html#note", "Canonical link was escaped or inherited incorrectly");
  }

  Document fragments;
  BlockWriter restricted(fragments, limits);
  options.fragmentLinksOnly = true;
  append(restricted);
  restricted.flush();
  check(calls == 1 && std::get<Paragraph>(fragments.blocks.at(0)).spans[0].link.empty(),
        "Fragment-only policy was bypassed by custom resolver");

  Document bounded;
  std::size_t work = 32;
  BlockWriter output(bounded, limits, limits.maxTextParagraphBytes, &work);
  options.fragmentLinksOnly = false;
  options.sharedWorkRemaining = &work;
  options.link = [](std::string_view) {
    return std::string(128, 'x');
  };
  limit([&] {
    append(output);
  });
}
} // namespace

int main() {
  try {
    writerContracts();
    sharedOutputAdmission();
    sharedStyleWork();
    canonicalLinks();
    std::cout << "Markup resolver, writer and cumulative-work contracts passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
