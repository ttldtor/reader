// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/document.hpp"
#include "reader/source_text.hpp"
#include "reader/syntax.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace reader;
using Bytes = std::vector<std::uint8_t>;

void check(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

class Fixtures {
public:
  Fixtures()
      : path(fs::temp_directory_path() /
             ("reader-source-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(path), "Cannot create private source fixtures");
  }

  ~Fixtures() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }

  fs::path path;
};

fs::path writeText(const Fixtures &fixtures, const std::string &name, std::string_view content) {
  const auto target = fixtures.path / name;
  std::ofstream output(target, std::ios::binary);
  check(bool(output), "Cannot open source fixture");
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  check(bool(output), "Cannot write source fixture");
  return target;
}

fs::path writeBytes(const Fixtures &fixtures, const std::string &name, const Bytes &bytes) {
  const auto target = fixtures.path / name;
  std::ofstream output(target, std::ios::binary);
  check(bool(output), "Cannot open byte fixture");
  if (!bytes.empty()) {
    output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  check(bool(output), "Cannot write byte fixture");
  return target;
}

template <typename F> void rejects(F operation, ErrorCode code, const char *message) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == code, message);
    return;
  }
  throw std::runtime_error("Expected ReaderError");
}

std::string blockText(const Document &document, std::size_t index) {
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(index));
  std::string result;
  for (const auto &span : paragraph.spans) {
    result += span.text;
  }
  return result;
}

void checkLines(const Document &document, const std::vector<std::string> &expected, const char *message) {
  check(document.blocks.size() == expected.size(), message);
  for (std::size_t index = 0; index < expected.size(); ++index) {
    check(blockText(document, index) == expected[index], message);
  }
}

bool hasToken(const Document &document, CodeToken token, std::string_view needle = {}) {
  for (const auto &block : document.blocks) {
    const auto *paragraph = std::get_if<Paragraph>(&block);
    if (!paragraph) {
      continue;
    }
    for (const auto &span : paragraph->spans) {
      if (span.token == token && (needle.empty() || span.text.find(needle) != std::string::npos)) {
        return true;
      }
    }
  }
  return false;
}

bool hasAnyEffectiveToken(const Document &document) {
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.token != CodeToken::NONE) {
          return true;
        }
      }
    }
  }
  return false;
}

void checkAllLanguages(const Document &document, std::string_view language, CodeLanguageSource source,
                       const char *message) {
  for (const auto &block : document.blocks) {
    const auto &paragraph = std::get<Paragraph>(block);
    check(paragraph.syntaxLanguage == language && paragraph.languageSource == source, message);
  }
}

struct SpanSnapshot {
  std::string text;
  CodeToken token{CodeToken::NONE};
  CodeToken authoredToken{CodeToken::NONE};
};

std::vector<std::vector<SpanSnapshot>> snapshot(const Document &document) {
  std::vector<std::vector<SpanSnapshot>> result;
  for (const auto &block : document.blocks) {
    const auto &paragraph = std::get<Paragraph>(block);
    std::vector<SpanSnapshot> spans;
    for (const auto &span : paragraph.spans) {
      spans.push_back({span.text, span.token, span.authoredToken});
    }
    result.push_back(std::move(spans));
  }
  return result;
}

bool sameSnapshot(const std::vector<std::vector<SpanSnapshot>> &left,
                  const std::vector<std::vector<SpanSnapshot>> &right) {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    const auto &a = left[index];
    const auto &b = right[index];
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t span = 0; span < a.size(); ++span) {
      if (a[span].text != b[span].text || a[span].token != b[span].token ||
          a[span].authoredToken != b[span].authoredToken) {
        return false;
      }
    }
  }
  return true;
}

Bytes utf16le(std::string_view text) {
  Bytes bytes{0xff, 0xfe};
  for (const auto ch : text) {
    bytes.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
    bytes.push_back(0);
  }
  return bytes;
}

void mappingAndFilenames() {
  struct Case {
    const char *path;
    const char *language;
  };

  const Case mapped[]{
    {"src/sample.cpp", "cpp"},
    {"include/sample.h", "cpp"},
    {"dir/Sample.PY", "python"},
    {"main.JSON", "json"},
    {"CMakeLists.txt", "cmake"},
    {"build/CMakeLists.txt", "cmake"},
    {"rules.CMAKE", "cmake"},
    {"Makefile", "makefile"},
    {"GNUmakefile", "makefile"},
    {"Dockerfile", "dockerfile"},
    {"run.sh", "bash"},
    {"query.sql", "sql"},
    {"config.YML", "yaml"},
    {"schema.xml", "xml"},
    {"settings.ini", "ini"},
    {"app.ts", "typescript"},
    {"app.tsx", "typescript"},
    {"lib.rs", "rust"},
    {"main.go", "go"},
    {"App.java", "java"},
    {"Program.cs", "csharp"},
    {"styles.css", "css"},
    {"notes.toml", "toml"},
    {".bashrc", "bash"},
    {"module.D", "d"},
    {"module.di", "d"},
    {"Program.fs", "fsharp"},
    {"Library.FSI", "fsharp"},
    {"script.fsx", "fsharp"},
    {"sum.R", "r"},
    {"legacy.pl", "perl"},
    {"choose.forth", "forth"},
    {"legacy.reb", "rebol"},
    {"sample.wxm", "maxima"},
    {"script.osx", "oscript"},
    {"window.gui", "gui4cli"},
    {"Greeter.mm", "objective-c"},
    {"source.mod", "modula"},
    {"source.m3", "modula"},
    {"source.mg", "modula"},
    {"source.i3", "modula"},
    {"source.ig", "modula"},
  };
  for (const auto &item : mapped) {
    check(sourceLanguageForPath(item.path) == item.language, "Source filename/extension mapping mismatch");
  }

  for (const auto *path :
       {"book.md", "book.markdown", "page.html", "page.htm", "page.xhtml", "book.txt", "book.text", "book.fb2",
        "book.epub", "book.mobi", "archive.zip", "unknown.unknown", "data.bin", "README"}) {
    check(sourceLanguageForPath(path).empty(), "Non-source or existing book path was classified as source");
  }
}

void testedLanguageFilenames() {
  struct Case {
    std::string_view profile;
    std::string_view filename;
    std::string_view hint;
  };

  // One representative name per previously tested language, not an alias count.
  // Forth/Rebol preserve the established .fs/F# and .r/R mappings.
  // OScript .osx and Gui4Cli .gui use actual source suffixes instead of sample-only names.
  constexpr Case cases[]{
    {"d", "main.d", "d"},
    {"fsharp", "Program.fsx", "fsharp"},
    {"cpp", "main.cpp", "cpp"},
    {"python", "hello.py", "python"},
    {"rust", "main.rs", "rust"},
    {"c", "add.c", "c"},
    {"csharp", "Program.cs", "csharp"},
    {"java", "Main.java", "java"},
    {"javascript", "app.js", "javascript"},
    {"typescript", "point.ts", "typescript"},
    {"go", "main.go", "go"},
    {"kotlin", "Main.kt", "kotlin"},
    {"swift", "main.swift", "swift"},
    {"scala", "Main.scala", "scala"},
    {"solidity", "Counter.sol", "plain"},
    {"objective-c", "Greeter.m", "plain"},
    {"ruby", "add.rb", "ruby"},
    {"php", "hello.php", "php"},
    {"perl", "hello.pl", "perl"},
    {"lua", "add.lua", "lua"},
    {"haskell", "Main.hs", "haskell"},
    {"ocaml", "add.ml", "ocaml"},
    {"sml", "add.sml", "sml"},
    {"clojure", "add.clj", "clojure"},
    {"scheme", "add.scm", "scheme"},
    {"lisp", "add.lisp", "lisp"},
    {"erlang", "demo.erl", "erlang"},
    {"elixir", "demo.ex", "elixir"},
    {"julia", "add.jl", "julia"},
    {"r", "sum.R", "r"},
    {"matlab", "add.m", "plain"},
    {"octave", "add.m", "plain"},
    {"maxima", "sample.mac", "plain"},
    {"sql", "report.sql", "sql"},
    {"bash", "hello.sh", "bash"},
    {"powershell", "hello.ps1", "powershell"},
    {"batch", "hello.cmd", "batch"},
    {"tcmd", "hello.btm", "tcmd"},
    {"cmake", "CMakeLists.txt", "cmake"},
    {"makefile", "Makefile", "makefile"},
    {"dockerfile", "Dockerfile", "dockerfile"},
    {"zig", "add.zig", "zig"},
    {"nim", "add.nim", "nim"},
    {"nix", "default.nix", "nix"},
    {"fortran", "sum.f90", "fortran"},
    {"pascal", "add.pas", "pascal"},
    {"ada", "hello.adb", "ada"},
    {"cobol", "hello.cob", "cobol"},
    {"eiffel", "hello.e", "plain"},
    {"modula", "add.mod", "modula"},
    {"smalltalk", "sum.st", "plain"},
    {"forth", "choose.forth", "forth"},
    {"postscript", "hello.ps", "postscript"},
    {"metapost", "path.mp", "metapost"},
    {"asy", "circle.asy", "asy"},
    {"pov", "scene.pov", "pov"},
    {"csound", "tone.csd", "csound"},
    {"vhdl", "demo.vhd", "vhdl"},
    {"verilog", "demo.v", "verilog"},
    {"specman", "packet.e", "plain"},
    {"fcst", "fb_add.st", "plain"},
    {"gdscript", "add.gd", "gdscript"},
    {"dart", "add.dart", "dart"},
    {"groovy", "add.groovy", "groovy"},
    {"coffeescript", "add.coffee", "coffeescript"},
    {"raku", "hello.raku", "raku"},
    {"rebol", "add.reb", "rebol"},
    {"tcl", "add.tcl", "tcl"},
    {"vbscript", "hello.vbs", "vbscript"},
    {"visualbasic", "Program.vb", "visualbasic"},
    {"visualprolog", "demo.pro", "plain"},
    {"pl/m", "add.plm", "pl/m"},
    {"flagship", "sum.prg", "flagship"},
    {"scriptol", "sum.sol", "plain"},
    {"oscript", "add.osx", "oscript"},
    {"magiksf", "add.magik", "magiksf"},
    {"kix", "add.kix", "kix"},
    {"kvirc", "add.kvs", "kvirc"},
    {"inno", "setup.iss", "inno"},
    {"nsis", "installer.nsi", "nsis"},
    {"gui4cli", "demo.gui", "gui4cli"},
    {"apdl", "beam.mac", "plain"},
    {"ecl", "filter.ecl", "ecl"},
    {"gap", "fact.g", "gap"},
    {"blitzbasic", "demo.bb", "blitzbasic"},
    {"freebasic", "sum.bas", "plain"},
    {"powerbasic", "sum.pb", "plain"},
    {"purebasic", "sum.pb", "plain"},
    {"clarion", "add.clw", "clarion"},
    {"dataflex", "demo.vw", "dataflex"},
    {"baan", "add.bc", "baan"},
    {"tads3", "hello.t", "plain"},
    {"tal", "add.tal", "tal"},
    {"tacl", "demo.tacl", "tacl"},
    {"stata", "demo.do", "stata"},
    {"sas", "numbers.sas", "sas"},
    {"au3", "sum.au3", "au3"},
    {"abl", "sum.p", "plain"},
    {"cil", "add.il", "cil"},
    {"asm", "add.s", "asm"},
  };

  std::set<std::string_view> profiles;

  for (const auto &item : cases) {
    check(profiles.insert(item.profile).second, "Filename coverage counted a language profile twice");
    check(canonicalCodeLanguage(item.profile) == item.profile, "Tested filename language is absent from the registry");

    const auto hint = sourceLanguageForPath(fs::path("virtual") / item.filename);

    check(hint == item.hint, "Tested language filename or documented alternative has the wrong source hint");
    check(!hint.empty() && canonicalCodeLanguage(hint) == hint, "Filename hint is not a canonical registered language");

    auto uppercase = std::string(item.filename);

    for (auto &character : uppercase)
      if (character >= 'a' && character <= 'z')
        character = static_cast<char>(character - ('a' - 'A'));

    check(sourceLanguageForPath(fs::path("virtual") / uppercase) == hint,
          "Source filename matching lost ASCII case folding");
  }

  check(profiles.size() == 100, "Filename coverage must contain exactly 100 distinct tested language profiles");

  std::set<std::string_view> suffixes;

  for (const auto suffix : sourceFileSuffixes()) {
    check(suffix.size() > 1 && suffix.front() == '.', "File chooser suffix must contain a leading dot");
    check(suffixes.insert(suffix).second, "File chooser source suffix is duplicated");

    const auto hint = sourceLanguageForPath("example" + std::string(suffix));

    check(!hint.empty() && canonicalCodeLanguage(hint) == hint,
          "Chooser suffix diverged from its canonical source mapping");
  }

  for (const auto name : {"Makefile", "Dockerfile", "CMakeLists.txt"})
    check(!suffixes.contains(name), "Explicit source filename leaked into the suffix-only chooser filter");

  for (const auto suffix : {".txt", ".md", ".html", ".htm", ".xhtml", ".fb2", ".epub"})
    check(!suffixes.contains(suffix), "Source chooser table captured an existing book suffix");
}

void ambiguousSourceHintsKeepExplicitOverride() {
  const std::string source = "immutable value = 42;\n";
  const Bytes bytes(source.begin(), source.end());
  const auto *selected = portals::findCodeLanguage("d");

  check(selected != nullptr, "Explicit override profile is unavailable");

  for (const auto suffix : {".m", ".e", ".st", ".sol", ".mac", ".pb", ".bas", ".pro", ".t", ".p"}) {
    const auto hint = sourceLanguageForPath("ambiguous" + std::string(suffix));

    check(hint == "plain", "Ambiguous source suffix silently selected one competing language");

    auto document = loadSourceText(bytes, {}, {}, hint);

    check(document.format == BookFormat::SOURCE, "Ambiguous source hint did not retain SOURCE format");
    prepareCodeHighlighting(document);

    for (const auto &block : document.blocks) {
      const auto &paragraph = std::get<Paragraph>(block);

      check(paragraph.codeLanguage == "plain" && paragraph.codeLanguageHintSource == CodeLanguageSource::FILENAME,
            "Ambiguous source lost its retained filename/plain provenance");
      check(paragraph.codeProfile == nullptr, "Plain filename hint started an arbitrary lexer");
    }

    SyntaxOptions overrideOptions;

    overrideOptions.language = "d";
    prepareCodeHighlighting(document, overrideOptions);

    for (const auto &block : document.blocks) {
      const auto &paragraph = std::get<Paragraph>(block);

      check(paragraph.codeProfile == selected && paragraph.codeProfileSource == CodeLanguageSource::OVERRIDE,
            "Explicit code language did not replace an ambiguous filename/plain hint");
      check(paragraph.codeLanguage == "plain" && paragraph.codeLanguageHintSource == CodeLanguageSource::FILENAME,
            "Explicit override changed the retained filename/plain provenance");
    }
  }
}

void sampleLoadingAndTokens(Fixtures &fixtures) {
  const std::string cppSource = "// \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xf0\x9f\x98\x80\r\n"
                                "int\tmain() {\r\n"
                                "  // note\r\n"
                                "  const char *s = \"hello\";\r\n"
                                "  return 42;  \r\n"
                                "}\r\n"
                                "\r\n"
                                "// end";
  const auto cppPath = writeText(fixtures, "authored.cpp", cppSource);
  auto cpp = loadBook(cppPath);

  check(cpp.format == BookFormat::SOURCE && formatName(cpp.format) == "Source", "C++ source format dispatch");
  check(cpp.source == cppPath && cpp.title == "authored", "Source path/title provenance");
  check(cpp.textLayout && cpp.textLayout->mode == TextMode::LITERAL && !cpp.textLayout->automatic,
        "Source text layout must be literal");
  check(cpp.textDecoding && cpp.textDecoding->encoding == TextEncoding::UTF8 &&
          cpp.textDecoding->origin == TextEncodingOrigin::UTF8_VALIDATED,
        "Source decoding provenance");
  const std::vector<std::string> cppLines{"// \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xf0\x9f\x98\x80",
                                          "int\tmain() {",
                                          "  // note",
                                          "  const char *s = \"hello\";",
                                          "  return 42;  ",
                                          "}",
                                          "",
                                          "// end"};
  checkLines(cpp, cppLines, "C++ literal lines, tabs, blank lines, Unicode and line endings were not preserved");

  std::size_t group{};
  for (const auto &block : cpp.blocks) {
    const auto &paragraph = std::get<Paragraph>(block);
    check(!paragraph.preformatted || group == 0 || paragraph.codeGroup == group,
          "Source lines did not share one code region");
    check(paragraph.preformatted && !paragraph.codeCandidate && paragraph.codeGroup != 0,
          "Source line paragraph metadata");
    check(paragraph.codeLanguage == "cpp" && paragraph.codeLanguageHintSource == CodeLanguageSource::FILENAME,
          "Source filename hint provenance before highlighting");
    if (group == 0) {
      group = paragraph.codeGroup;
    }
  }

  highlightCode(cpp);
  checkAllLanguages(cpp, "cpp", CodeLanguageSource::FILENAME, "C++ filename language provenance after highlight");
  check(hasToken(cpp, CodeToken::KEYWORD, "return"), "C++ keyword roles were not produced by the existing lexer");
  check(hasToken(cpp, CodeToken::COMMENT, "note"), "C++ comment role was not produced");
  check(hasToken(cpp, CodeToken::NUMBER, "42"), "C++ numeric role was not produced");
  check(hasToken(cpp, CodeToken::STRING, "hello"), "C++ string role was not produced");
  checkLines(cpp, cppLines, "C++ highlighting changed source text or coordinates");

  const auto pyPath = writeText(fixtures, "greet.py",
                                "def greet(name):\n    # comment\n    return \"hello \xd1\x82\xd0\xb5\xd0\xba"
                                "\xd1\x81\xd1\x82\"\n");
  auto python = loadBook(pyPath);
  check(python.format == BookFormat::SOURCE && python.title == "greet", "Python source dispatch");
  checkLines(python,
             {"def greet(name):", "    # comment", "    return \"hello \xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82\""},
             "Python literal lines were not preserved");
  highlightCode(python);
  checkAllLanguages(python, "python", CodeLanguageSource::FILENAME, "Python filename language provenance");
  check(hasToken(python, CodeToken::KEYWORD, "def") && hasToken(python, CodeToken::KEYWORD, "return") &&
          hasToken(python, CodeToken::COMMENT, "comment") && hasToken(python, CodeToken::STRING, "hello"),
        "Python tokens were not produced by the shared registry");
  checkLines(python,
             {"def greet(name):", "    # comment", "    return \"hello \xd1\x82\xd0\xb5\xd0\xba\xd1\x81\xd1\x82\""},
             "Python highlighting changed source text");

  const auto jsonPath = writeText(fixtures, "sample.json", "{\"name\": \"demo\", \"count\": 42, \"enabled\": true}\n");
  auto json = loadBook(jsonPath);
  check(json.format == BookFormat::SOURCE && json.blocks.size() == 1, "JSON source dispatch/final LF handling");
  highlightCode(json);
  checkAllLanguages(json, "json", CodeLanguageSource::FILENAME, "JSON filename language provenance");
  check(hasToken(json, CodeToken::STRING, "demo") && hasToken(json, CodeToken::NUMBER, "42"),
        "JSON tokens were not produced by the shared registry");
  check(hasToken(json, CodeToken::ATTRIBUTE, "name") && hasToken(json, CodeToken::ATTRIBUTE, "count") &&
          hasToken(json, CodeToken::KEYWORD, "true") && hasToken(json, CodeToken::OPERATOR, "{"),
        "JSON property, keyword and operator roles were not produced by the legacy style fallback");
  checkLines(json, {"{\"name\": \"demo\", \"count\": 42, \"enabled\": true}"}, "JSON text changed");

  const auto jsonErrorPath = writeText(fixtures, "error.json", "{\"bad\": @\n}\n");
  auto jsonError = loadBook(jsonErrorPath);
  highlightCode(jsonError);
  checkAllLanguages(jsonError, "json", CodeLanguageSource::FILENAME, "JSON error sample provenance");
  check(hasToken(jsonError, CodeToken::ERROR, "@") && hasToken(jsonError, CodeToken::ATTRIBUTE, "bad") &&
          hasToken(jsonError, CodeToken::OPERATOR, "}"),
        "JSON error role was not produced by the legacy style fallback");
  checkLines(jsonError, {"{\"bad\": @", "}"}, "JSON error highlighting changed source text");

  const auto cmakePath =
    writeText(fixtures, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.25)\nadd_executable(app main.cpp)\n");
  auto cmake = loadBook(cmakePath);
  check(cmake.format == BookFormat::SOURCE && cmake.title == "CMakeLists", "CMakeLists.txt filename dispatch");
  checkLines(cmake, {"cmake_minimum_required(VERSION 3.25)", "add_executable(app main.cpp)"},
             "CMakeLists.txt literal lines");
  highlightCode(cmake);
  checkAllLanguages(cmake, "cmake", CodeLanguageSource::FILENAME, "CMake filename language provenance");

  const auto shellPath = writeText(fixtures, "safety.sh", "touch sentinel.txt\n$(touch sentinel2.txt)\n");
  auto shell = loadBook(shellPath);
  highlightCode(shell);
  check(shell.format == BookFormat::SOURCE && !fs::exists(fixtures.path / "sentinel.txt") &&
          !fs::exists(fixtures.path / "sentinel2.txt"),
        "Source layer evaluated or spawned shell commands");
}

void additionalLanguageSources(Fixtures &fixtures) {
  struct Case {
    const char *filename;
    const char *language;
    const char *source;
    const char *keyword;
  };

  const Case examples[]{
    {"sample.d", "d", "module sample;\nimmutable int answer = 42;\nstring title = \"D\";\n", "immutable"},
    {"sample.fs", "fsharp", "module Sample\nlet answer = 42\nlet title = \"FSharp\"\n", "let"},
  };

  for (const auto &example : examples) {
    const auto path = writeText(fixtures, example.filename, example.source);
    auto document = loadBook(path);

    check(document.format == BookFormat::SOURCE, "D/F# file did not route to standalone source");
    highlightCode(document);
    checkAllLanguages(document, example.language, CodeLanguageSource::FILENAME,
                      "D/F# filename provenance did not reach the shared lexer");
    check(hasToken(document, CodeToken::KEYWORD, example.keyword), std::string(example.filename) + ": keyword role missing for " + example.keyword);
    check(hasToken(document, CodeToken::NUMBER, "42"),
          std::string(example.filename) + ": numeric literal was not colored");
    check(hasToken(document, CodeToken::STRING), std::string(example.filename) + ": string literal was not colored");
  }
}

void embeddedLanguageBlocks(Fixtures &fixtures) {
  const auto markdown =
    writeText(fixtures, "code-blocks.md",
              "Before prose.\n\n```f#\nlet answer = 42\nlet title = \"Markdown\"\n```\n\nAfter prose.\n");
  auto markdownDocument = loadBook(markdown);

  highlightCode(markdownDocument);
  check(hasToken(markdownDocument, CodeToken::KEYWORD, "let") && hasToken(markdownDocument, CodeToken::NUMBER, "42") &&
          hasToken(markdownDocument, CodeToken::STRING, "Markdown"),
        "F# Markdown fence did not share the source language/role pipeline");

  const std::string expected = "  let answer = 42\n\n  let title = \"Book\"\n";
  const auto fb2 = writeText(fixtures, "code-blocks.fb2", R"xml(<?xml version="1.0"?>
<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0" xmlns:l="http://www.w3.org/1999/xlink">
<description><title-info><book-title>FSharp samples</book-title></title-info></description>
<body><section><p>Prose <code>inline code</code>

  <emphasis>stays prose.</emphasis></p><p id="sample">
<code data-language="f#">  <a l:href="#note">let</a> <a l:href="#note">answer</a><a l:href="#note"> = 42</a>

  <a l:href="#note">let title = "Book"</a>
</code>
</p><p>After prose.</p><p id="note">A note.</p></section></body></FictionBook>)xml");
  auto document = loadBook(fb2);
  std::size_t codeIndex = document.blocks.size();

  for (std::size_t index = 0; index < document.blocks.size(); ++index) {
    if (const auto *paragraph = std::get_if<Paragraph>(&document.blocks[index]);
        paragraph && paragraph->codeLanguage == "f#") {
      codeIndex = index;
      check(paragraph->preformatted && paragraph->codeGroup != 0 && !paragraph->codeCandidate,
            "Authored XML code must retain literal layout and one explicit group");
    }
  }

  check(codeIndex != document.blocks.size() && blockText(document, codeIndex) == expected,
        "FB2 code lost indentation, a newline or the blank line before highlighting");
  const auto linkProjection = [](const Paragraph &paragraph) {
    std::vector<std::pair<std::string, bool>> links;
    for (const auto &span : paragraph.spans) {
      links.insert(links.end(), span.text.size(), {span.link, span.underline});
    }
    return links;
  };
  const auto originalLinks = linkProjection(std::get<Paragraph>(document.blocks[codeIndex]));
  check(originalLinks.at(expected.find("answer")) == std::pair<std::string, bool>{"#note", true},
        "FB2 loader did not preserve the authored answer link before highlighting");
  const auto &prose = std::get<Paragraph>(document.blocks.front());

  check(prose.codeGroup == 0 && !prose.preformatted && blockText(document, 0) == "Prose inline code stays prose.",
        "Inline FB2 code changed its enclosing prose into a source block");
  highlightCode(document);
  check(blockText(document, codeIndex) == expected, "FB2 highlighting changed logical code bytes");
  check(hasToken(document, CodeToken::KEYWORD, "let") && hasToken(document, CodeToken::NUMBER, "42") &&
          hasToken(document, CodeToken::STRING, "Book"),
        "FB2 code roles did not use the authored F# language");
  const auto &highlighted = std::get<Paragraph>(document.blocks[codeIndex]);

  check(highlighted.syntaxLanguage == "fsharp" && highlighted.languageSource == CodeLanguageSource::AUTHOR,
        "FB2 source language provenance was not preserved");
  check(linkProjection(highlighted) == originalLinks,
        "Code highlighting changed an authored FB2 link or underline at an original byte offset");

  const auto pretty = writeText(fixtures, "pretty-code-contents.fb2", R"xml(<?xml version="1.0"?>
<FictionBook><description><title-info><book-title>Code samples</book-title></title-info></description>
<body><section id="chapter"><title>
  <p>Source examples</p>
</title><p><code data-language="d">int value = 42;</code></p></section></body></FictionBook>)xml");
  const auto prettyDocument = loadBook(pretty);
  check(!prettyDocument.contents.empty() && prettyDocument.contents.front().title == "Source examples",
        "Preserving CODE whitespace changed a formatted FB2 contents caption");
}

void encodingAndStandaloneLoader(Fixtures &fixtures) {
  const auto cp1251Path = writeBytes(fixtures, "cp1251.py", {'#', ' ', 0xcf, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2, '\n'});
  LoadOptions cp1251Options;
  cp1251Options.textEncoding = TextEncoding::WINDOWS_1251;
  auto cp1251 = loadBook(cp1251Path, {}, cp1251Options);
  check(cp1251.format == BookFormat::SOURCE && cp1251.textDecoding &&
          cp1251.textDecoding->encoding == TextEncoding::WINDOWS_1251 &&
          cp1251.textDecoding->origin == TextEncodingOrigin::EXPLICIT,
        "Explicit legacy source decoding provenance");
  checkLines(cp1251, {"# \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82"}, "CP1251 source decoding");
  highlightCode(cp1251);
  checkAllLanguages(cp1251, "python", CodeLanguageSource::FILENAME, "Decoded source highlighting");

  LoadOptions strictOptions;
  strictOptions.textEncoding = TextEncoding::STRICT_AUTO;
  try {
    (void)loadBook(cp1251Path, {}, strictOptions);
    throw std::runtime_error("Strict UTF-8 accepted legacy source bytes");
  } catch (const TextEncodingError &) {
  }

  const auto utf16Path = writeBytes(fixtures, "wide.py", utf16le("def wide():\n    return 7\n"));
  auto utf16 = loadBook(utf16Path);
  check(utf16.format == BookFormat::SOURCE && utf16.textDecoding &&
          utf16.textDecoding->encoding == TextEncoding::UTF16_LE &&
          utf16.textDecoding->origin == TextEncodingOrigin::BOM,
        "UTF-16 source BOM provenance");
  checkLines(utf16, {"def wide():", "    return 7"}, "UTF-16 source line decoding");
  highlightCode(utf16);
  checkAllLanguages(utf16, "python", CodeLanguageSource::FILENAME, "UTF-16 source highlighting");

  const auto crPath = writeText(fixtures, "crlf.py", "a = 1\rb = 2\r\nc = 3");
  auto cr = loadBook(crPath);
  checkLines(cr, {"a = 1", "b = 2", "c = 3"}, "Lone CR/CRLF normalization policy");

  const Bytes directBytes{'d', 'e', 'f', ' ', 'f', '(', ')', ':', '\n', ' ',
                          ' ', 'r', 'e', 't', 'u', 'r', 'n', ' ', '1',  '\n'};
  auto direct = loadSourceText(directBytes, {}, {}, "py");
  check(direct.format == BookFormat::SOURCE && direct.textLayout && direct.textLayout->mode == TextMode::LITERAL &&
          !direct.textLayout->automatic,
        "Standalone source loader metadata");
  checkLines(direct, {"def f():", "  return 1"}, "Standalone source literal lines");
  const auto &directParagraph = std::get<Paragraph>(direct.blocks.front());
  check(directParagraph.codeLanguage == "python" &&
          directParagraph.codeLanguageHintSource == CodeLanguageSource::FILENAME && directParagraph.codeGroup != 0,
        "Standalone source loader retained hint/provenance");
  highlightCode(direct);
  checkAllLanguages(direct, "python", CodeLanguageSource::FILENAME, "Standalone source loader highlighting");
  rejects(
    [&] {
      (void)loadSourceText(directBytes, {}, {}, "not-a-language");
    },
    ErrorCode::INVALID_DOCUMENT, "Unknown standalone source language hint accepted");
  LoadOptions invalidMode;
  invalidMode.textMode = static_cast<TextMode>(99);
  rejects(
    [&] {
      (void)loadSourceText(directBytes, invalidMode, {}, "python");
    },
    ErrorCode::INVALID_DOCUMENT, "Invalid source text mode accepted");
}

void provenanceOverrideAndIdempotence(Fixtures &fixtures) {
  const auto path = writeText(fixtures, "area.py", "def area():\n    return 42\n");
  auto document = loadBook(path);
  highlightCode(document);
  checkAllLanguages(document, "python", CodeLanguageSource::FILENAME, "Initial source provenance");
  const auto initial = snapshot(document);

  highlightCode(document);
  checkAllLanguages(document, "python", CodeLanguageSource::FILENAME, "Repeated highlight lost filename provenance");
  check(sameSnapshot(initial, snapshot(document)), "Repeated default highlighting was not idempotent");

  SyntaxOptions overrideOptions;
  overrideOptions.language = "ruby";
  highlightCode(document, overrideOptions);
  checkAllLanguages(document, "ruby", CodeLanguageSource::OVERRIDE,
                    "Explicit syntax language did not override filename hint");
  checkLines(document, {"def area():", "    return 42"}, "Override changed source text");

  highlightCode(document);
  checkAllLanguages(document, "python", CodeLanguageSource::FILENAME,
                    "Default highlight did not restore filename hint provenance");
  check(sameSnapshot(initial, snapshot(document)), "Restored default highlighting differed from initial state");

  SyntaxOptions off;
  off.mode = SyntaxMode::OFF;
  off.language = "ruby";
  highlightCode(document, off);
  check(!hasAnyEffectiveToken(document), "Syntax off retained effective token roles");
  for (const auto &block : document.blocks) {
    const auto &paragraph = std::get<Paragraph>(block);
    check(paragraph.syntaxLanguage.empty() && paragraph.languageSource == CodeLanguageSource::NONE,
          "Syntax off retained effective language/provenance");
    check(paragraph.codeLanguage == "python" && paragraph.codeLanguageHintSource == CodeLanguageSource::FILENAME,
          "Syntax off erased retained source hint provenance");
  }
  checkLines(document, {"def area():", "    return 42"}, "Syntax off changed source text");

  highlightCode(document);
  checkAllLanguages(document, "python", CodeLanguageSource::FILENAME, "Highlight after off lost source provenance");
  check(sameSnapshot(initial, snapshot(document)), "Highlight after off was not idempotent");

  SyntaxOptions limited;
  limited.maxBlockBytes = 8;
  highlightCode(document, limited);
  check(!hasAnyEffectiveToken(document), "Oversized source region retained computed tokens");
  for (const auto &block : document.blocks) {
    const auto &paragraph = std::get<Paragraph>(block);
    check(paragraph.syntaxLanguage.empty() && paragraph.languageSource == CodeLanguageSource::NONE,
          "Oversized source region retained computed language/provenance");
    check(paragraph.codeLanguage == "python" && paragraph.codeLanguageHintSource == CodeLanguageSource::FILENAME,
          "Oversized source fallback erased retained filename hint");
  }
  checkLines(document, {"def area():", "    return 42"}, "Oversized source fallback changed source text");
  highlightCode(document);
  checkAllLanguages(document, "python", CodeLanguageSource::FILENAME,
                    "Highlight after bounded fallback lost source provenance");
  check(sameSnapshot(initial, snapshot(document)), "Highlight after bounded fallback was not idempotent");

  auto authored = loadBook(writeText(fixtures, "book_hint.py", "x = 1\n"));
  for (auto &block : authored.blocks) {
    std::get<Paragraph>(block).codeLanguageHintSource = CodeLanguageSource::AUTHOR;
  }
  highlightCode(authored, overrideOptions);
  checkAllLanguages(authored, "python", CodeLanguageSource::AUTHOR,
                    "Author-declared book language hint lost precedence to explicit override");
}

void rejectionsAndLimits(Fixtures &fixtures) {
  const auto unknown = writeText(fixtures, "unknown.unknown", "int main() { return 0; }\n");
  rejects(
    [&] {
      (void)loadBook(unknown);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Unknown extension was loaded as source");

  const auto binary = writeBytes(fixtures, "payload.bin", {0x00, 0x01, 0x02, 0xff, 0x10});
  rejects(
    [&] {
      (void)loadBook(binary);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Unknown binary extension was not rejected as unsupported");

  const auto disguisedPdf = writeText(fixtures, "looks_like_source.cpp", "%PDF-1.4\n%binary payload\n");
  rejects(
    [&] {
      (void)loadBook(disguisedPdf);
    },
    ErrorCode::UNSUPPORTED_FORMAT, "Strong PDF signature lost precedence to source filename");

  const auto nulPath = writeBytes(fixtures, "binary-nul.py", {'p', 'r', 'i', 'n', 't', '(', '1', ')', '\0', '\n'});
  LoadOptions utf8Options;
  utf8Options.textEncoding = TextEncoding::UTF8;
  try {
    (void)loadBook(nulPath, {}, utf8Options);
    throw std::runtime_error("Source with binary NUL was accepted");
  } catch (const TextEncodingError &) {
    throw std::runtime_error("Binary NUL was misclassified as retryable text encoding");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Binary NUL source used wrong error category");
  }

  const auto malformedPath = writeBytes(fixtures, "malformed.py", {0xc3, 0x28});
  try {
    (void)loadBook(malformedPath, {}, utf8Options);
    throw std::runtime_error("Malformed UTF-8 source was accepted");
  } catch (const TextEncodingError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT, "Malformed source encoding error category");
  }

  const auto limitsPath = writeText(fixtures, "limit.cpp", "int a;\nint b;\nconst char *s = \"long line\";\n");
  Limits fileLimit;
  fileLimit.maxFileBytes = 1;
  rejects(
    [&] {
      (void)loadBook(limitsPath, fileLimit);
    },
    ErrorCode::LIMIT_EXCEEDED, "Source file limit not enforced");
  Limits expandedLimit;
  expandedLimit.maxExpandedBytes = 4;
  rejects(
    [&] {
      (void)loadBook(limitsPath, expandedLimit);
    },
    ErrorCode::LIMIT_EXCEEDED, "Source expanded limit not enforced");
  Limits paragraphLimit;
  paragraphLimit.maxTextParagraphBytes = 4;
  rejects(
    [&] {
      (void)loadBook(limitsPath, paragraphLimit);
    },
    ErrorCode::LIMIT_EXCEEDED, "Source paragraph limit not enforced");
  Limits blockLimit;
  blockLimit.maxBlocks = 1;
  rejects(
    [&] {
      (void)loadBook(limitsPath, blockLimit);
    },
    ErrorCode::LIMIT_EXCEEDED, "Source block limit not enforced");
}

void existingBookPathsPreserved(Fixtures &fixtures) {
  const auto markdownPath = writeText(fixtures, "notes.md", "# Heading\n\nParagraph text.\n");
  const auto markdown = loadBook(markdownPath);
  check(markdown.format == BookFormat::MARKDOWN, "Markdown extension no longer routes to Markdown");
  const auto &heading = std::get<Paragraph>(markdown.blocks.front());
  check(heading.heading == 1 && heading.codeLanguage.empty() && heading.codeGroup == 0,
        "Markdown heading semantics changed");

  const auto htmlPath =
    writeText(fixtures, "page.html", "<!doctype html><html><body><p>Hello <b>world</b></p></body></html>");
  const auto html = loadBook(htmlPath);
  check(html.format == BookFormat::HTML, "HTML extension no longer routes to HTML");
  bool hello{};
  for (const auto &block : html.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        hello = hello || span.text.find("Hello") != std::string::npos;
      }
    }
  }
  check(hello, "HTML parsing semantics changed");

  const auto textPath = writeText(fixtures, "notes.txt", "alpha\nbeta\n");
  const auto text = loadBook(textPath);
  check(text.format == BookFormat::TEXT && text.textLayout && text.textLayout->mode == TextMode::LITERAL &&
          text.blocks.size() == 2,
        "TXT extension no longer routes to plain text");
  const auto &first = std::get<Paragraph>(text.blocks.front());
  check(first.codeLanguage.empty() && first.codeGroup == 0 && first.preformatted,
        "Plain text paragraph semantics changed");
}
} // namespace

int main() {
  try {
    Fixtures fixtures;
    mappingAndFilenames();
    testedLanguageFilenames();
    ambiguousSourceHintsKeepExplicitOverride();
    sampleLoadingAndTokens(fixtures);
    additionalLanguageSources(fixtures);
    embeddedLanguageBlocks(fixtures);
    encodingAndStandaloneLoader(fixtures);
    provenanceOverrideAndIdempotence(fixtures);
    rejectionsAndLimits(fixtures);
    existingBookPathsPreserved(fixtures);
    std::cout << "Standalone source loader, syntax reuse, encoding and limit checks passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Source text test failure: " << error.what() << '\n';
    return 1;
  }
}
