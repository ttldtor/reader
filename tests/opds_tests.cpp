// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/document.hpp"
#include "reader/opds.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace reader;
static_assert(!std::is_nothrow_move_constructible_v<OpdsEntry>);
static_assert(!std::is_nothrow_move_constructible_v<OpdsFeed>);
static_assert(std::is_nothrow_move_assignable_v<OpdsEntry>);
static_assert(std::is_nothrow_move_assignable_v<OpdsFeed>);

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

void rejects(const std::function<void()> &action) {
  try {
    action();
  } catch (const ReaderError &) {
    return;
  }
  throw std::runtime_error("Expected ReaderError");
}

void feedTests() {
  const auto xml =
    R"xml(<?xml version="1.0"?><a:feed xmlns:a="http://www.w3.org/2005/Atom" xmlns:d="http://purl.org/dc/terms/" xml:base="../base/">
    <a:title>Books</a:title><a:link rel="search" type="application/atom+xml" href="search?q={searchTerms}"/>
    <a:entry xml:base="authors/"><a:id>urn:one</a:id><a:title>Книга <em xmlns="http://www.w3.org/1999/xhtml">одна</em></a:title>
      <a:author><a:name>Иванов</a:name></a:author><d:language>ru</d:language><d:identifier>978-1</d:identifier>
      <a:link rel="http://opds-spec.org/acquisition/open-access" type="application/fb2+zip" href="../book.fb2.zip"/>
      <a:link rel="http://opds-spec.org/acquisition/buy" type="application/epub+zip" href="buy"/></a:entry></a:feed>)xml";
  auto feed = parseOpdsFeed(xml, "https://example.test/catalog/index.xml");
  check(feed.title == "Books" && feed.entries.size() == 1, "Feed title/count");
  const auto &entry = feed.entries[0];
  check(entry.id == "urn:one" && entry.metadata.title == "Книга одна" && entry.metadata.authors[0] == "Иванов",
        "Metadata");
  check(entry.metadata.language == "ru" && entry.metadata.identifiers[0].value == "978-1", "DC metadata");
  check(entry.links[0].url == "https://example.test/base/book.fb2.zip", "XML base resolution");
  check(isOpdsAcquisition(entry.links[0]) && !isOpdsAcquisition(entry.links[1]), "Acquisition relation");
  check(opdsFormatExtension(entry.links[0].type) == ".fb2.zip", "FB2 ZIP MIME");
  auto mixed = entry.links[0];
  mixed.rel += " http://opds-spec.org/acquisition/buy";
  check(!isOpdsAcquisition(mixed), "Restricted relation must win over generic");
  mixed = entry.links[0];
  mixed.indirect = true;
  check(!isOpdsAcquisition(mixed), "Indirect acquisition must not be downloaded");
  check(feed.links[0].url == "https://example.test/base/search?q={searchTerms}", "Search template resolution");
  check(expandOpdsSearch(feed.links[0].url, "ёж & tea") ==
          "https://example.test/base/search?q=%D1%91%D0%B6%20%26%20tea",
        "UTF-8 search");
  auto single = parseOpdsFeed(R"(<entry xmlns="http://www.w3.org/2005/Atom"><id>x</id><title>One</title></entry>)",
                              "https://example.test/book");
  check(single.entries.size() == 1 && single.entries[0].id == "x", "Single entry");
  auto copy = feed;
  OpdsFeed moved(std::move(copy));
  check(moved.entries[0].id == "urn:one" && feed.entries[0].id == "urn:one", "Owning feed move and copy");
  auto indirect = parseOpdsFeed(
    R"(<entry xmlns="http://www.w3.org/2005/Atom" xmlns:o="http://opds-spec.org/2010/catalog"><id>x</id><link rel="http://opds-spec.org/acquisition" type="application/epub+zip" href="/book"><o:indirectAcquisition type="application/pdf"/></link></entry>)",
    "https://example.test/");
  check(indirect.entries[0].links[0].indirect && !isOpdsAcquisition(indirect.entries[0].links[0]), "Indirect XML link");
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="urn:not-atom"><entry><id>x</id></entry></feed>)", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><title>x</title></entry></feed>)",
                  "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed("<!DOCTYPE feed [<!ENTITY x SYSTEM 'file:///secret'>]><feed/>", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(std::string("<feed>") + std::string("\xff", 1) + "</feed>", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(std::string("<feed>") + char(1) + "</feed>", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>&#1;</title></feed>)", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>x&#0;y</title></feed>)", "https://example.test/");
  });
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>&unknown;</title></feed>)",
                  "https://example.test/");
  });
  auto literal = parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title><![CDATA[&#0;]]></title></feed>)",
                               "https://example.test/");
  check(literal.title == "&#0;", "CDATA reference is literal");
  rejects([] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><link href="file:///secret"/></feed>)",
                  "https://example.test/");
  });
  OpdsLimits limits;
  limits.maxEntries = 1;
  rejects([&] {
    parseOpdsFeed(
      R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><id>x</id></entry><entry><id>y</id></entry></feed>)",
      "https://example.test/", limits);
  });
  limits = {};
  limits.maxDepth = 3;
  rejects([&] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><entry><id><b>x</b></id></entry></feed>)",
                  "https://example.test/", limits);
  });
  limits = {};
  limits.maxLinks = 1;
  rejects([&] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><link href="a"/><link href="b"/></feed>)",
                  "https://example.test/", limits);
  });
  limits = {};
  limits.maxAuthors = 1;
  rejects([&] {
    parseOpdsFeed(
      R"(<entry xmlns="http://www.w3.org/2005/Atom"><id>x</id><author><name>One</name></author><author><name>Two</name></author></entry>)",
      "https://example.test/", limits);
  });
  limits = {};
  limits.maxNodes = 2;
  rejects([&] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>Title</title></feed>)", "https://example.test/",
                  limits);
  });
  limits = {};
  limits.maxDepth = 100000;
  rejects([&] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"/>)", "https://example.test/", limits);
  });
  limits = {};
  limits.maxRetainedBytes = 10;
  rejects([&] {
    parseOpdsFeed(R"(<feed xmlns="http://www.w3.org/2005/Atom"><title>too long</title></feed>)",
                  "https://example.test/", limits);
  });
}

void diagnosticTests() {
  const auto rejected = [](std::string_view xml, std::string_view reason) {
    try {
      (void)parseOpdsFeed(xml, "https://example.test/catalogue?private=not-shown");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Response diagnostic changed error category");
      check(std::string_view(error.what()).find(reason) != std::string_view::npos, "Missing response explanation");
      check(std::string_view(error.what()).find("private") == std::string_view::npos, "URL leaked into diagnostic");

      return;
    }

    throw std::runtime_error("Invalid catalogue was accepted");
  };

  rejected("", "No OPDS catalogue document");
  rejected("<?xml version=\"1.0\" encoding=\"UTF-8\"?>", "No OPDS catalogue document");
  rejected("  <!-- no catalogue --> ", "No OPDS catalogue document");
  rejected("<feed xmlns=\"http://www.w3.org/2005/Atom\"><entry>", "Malformed or incomplete");
  rejected("<html><body>Unavailable</body></html>", "HTML page");
  rejected("<catalogue/>", "not an OPDS Atom feed");
  rejected("<!DOCTYPE html><html/>", "DTDs are not supported");
}

void searchTests() {
  auto templ = parseOpdsSearch(
    R"(<o:OpenSearchDescription xmlns:o="http://a9.com/-/spec/opensearch/1.1/" xml:base="/catalog/"><o:Url type="application/atom+xml" template="find?q={searchTerms}&amp;x={custom?}&amp;n={count}"/></o:OpenSearchDescription>)",
    "https://example.test/root");
  check(expandOpdsSearch(templ, "a b") == "https://example.test/catalog/find?q=a%20b&x=&n=100", "OpenSearch template");
  rejects([] {
    expandOpdsSearch("https://example.test/?q={searchTerms}&x={custom}", "x");
  });
  rejects([] {
    expandOpdsSearch("https://example.test/?q={searchTerms", "x");
  });
  rejects([] {
    expandOpdsSearch("https://example.test/?q=none", "x");
  });
  rejects([] {
    parseOpdsSearch(
      R"(<OpenSearchDescription xmlns="http://a9.com/-/spec/opensearch/1.1/"><Url type="application/atom+xml" template="https://example.test/?q={searchTerms}&amp;x={required}"/></OpenSearchDescription>)",
      "https://example.test/");
  });
}

void descriptionTests() {
  const auto parse = [](std::string body, OpdsLimits limits = {}) {
    return parseOpdsFeed("<entry xmlns=\"http://www.w3.org/2005/Atom\"><id>x</id>" + body + "</entry>",
                         "https://example.test/", limits)
      .entries.front()
      .description;
  };
  check(parse("<content>fallback</content><summary>Привет &amp; мир</summary>") == "Привет & мир",
        "Summary takes precedence over content");
  check(parse("<summary>  </summary><content>  Fallback  text  </content>") == "Fallback text",
        "Empty summary falls back to content");
  check(parse("<summary>First\nSecond</summary>") == "First\nSecond", "Plain text line breaks are retained");
  check(parse("<content src=\"https://example.test/external\"/>").empty(), "External content is ignored");
  check(parse("<content type=\"image/png\">ignored</content>").empty(), "Non-text content is ignored");
  check(parse("<summary type=\"html\">&lt;p&gt;First &amp;amp; second&lt;/p&gt;&lt;script&gt;evil&lt;/script&gt;"
              "&lt;style&gt;bad&lt;/style&gt;&lt;p&gt;&lt;b&gt;Next&lt;/b&gt;&lt;br&gt;line&lt;/p&gt;</summary>") ==
          "First & second\nNext\nline",
        "Escaped HTML is parsed, scripts omitted and paragraphs retained");
  check(parse("<summary type=\"html\">&lt;p&gt;Hello &lt;b&gt;world&lt;/p&gt; &lt;p&gt;Second</summary>") ==
          "Hello world\nSecond",
        "Malformed HTML remains readable");
  check(parse("<summary type=\"xhtml\"><div xmlns=\"http://www.w3.org/1999/xhtml\"><p>Один</p>"
              "<script>evil</script><style>bad</style><p>Два <b>три</b></p></div></summary>") == "Один\nДва три",
        "XHTML children are sanitized");
  check(parse("<summary type=\"text\">safe<script>evil</script> end</summary>") == "safe end",
        "Elements in text do not leak script text");
  OpdsLimits limits;
  limits.maxDescriptionBytes = 4;
  check(parse("<content>too long</content><summary>good</summary>", limits) == "good",
        "A short summary overrides an oversized preceding content");
  check(parse("<summary>good</summary><content>too long</content>", limits) == "good",
        "A short summary overrides an oversized following content");
  check(parse("<content type=\"html\">&lt;p&gt;&lt;b&gt;&lt;i&gt;deep&lt;/i&gt;&lt;/b&gt;&lt;/p&gt;</content>"
              "<summary>good</summary>",
              limits) == "good",
        "A short summary skips an invalid oversized HTML payload");
  rejects([&] {
    (void)parse("<summary> </summary><content>too long</content>", limits);
  });
  check(parse("<summary>ёж</summary>", limits) == "ёж", "UTF-8 byte limit inclusive");
  check(parse("<summary type=\"xhtml\"><p>abcd</p></summary>", limits) == "abcd", "XHTML edge");
  rejects([&] {
    (void)parse("<summary>ёжx</summary>", limits);
  });
  limits = {};
  limits.maxDescriptionBytes++;
  rejects([&] {
    (void)parse("<summary>x</summary>", limits);
  });
  limits = {};
  limits.maxRetainedBytes = 23; // URL and entry id also consume the retained budget.
  rejects([&] {
    (void)parse("<summary>12345</summary>", limits);
  });
  rejects([&] {
    (void)parse("<summary>&#1;</summary>");
  });
  auto entry = parseOpdsFeed("<entry xmlns=\"http://www.w3.org/2005/Atom\"><id>x</id><summary>copy</summary></entry>",
                             "https://example.test/")
                 .entries.front();
  auto copy = entry;
  OpdsEntry moved(std::move(copy));
  check(moved.description == "copy" && entry.description == "copy", "Description copy and move ownership");
}
} // namespace

int main() {
  try {
    feedTests();
    diagnosticTests();
    searchTests();
    descriptionTests();
    std::cout << "OPDS parser tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
