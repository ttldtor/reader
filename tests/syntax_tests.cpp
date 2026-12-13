// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/syntax/lexer_document.hpp"
#include "reader/syntax.hpp"
#include <algorithm>
#include <atomic>
#include <barrier>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>
#ifdef _MSC_VER
#  include <crtdbg.h>
#  include <cstdlib>
#endif

namespace {
using namespace reader;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

Span span(std::string text) {
  Span result;

  result.text = std::move(text);

  return result;
}

Document code(std::string text, std::string language = {}, bool candidate = false) {
  Document result;
  Paragraph paragraph;

  paragraph.spans.push_back(span(std::move(text)));
  paragraph.codeGroup = 1;
  paragraph.codeCandidate = candidate;
  paragraph.codeLanguage = std::move(language);
  paragraph.preformatted = !candidate;
  result.blocks.push_back(std::move(paragraph));

  return result;
}

std::string text(const Document &document) {
  std::string result;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        result += span.text;
      }
    }
  }

  return result;
}

const Paragraph &first(const Document &document) {
  return std::get<Paragraph>(document.blocks.front());
}

bool hasToken(const Document &document, CodeToken token, std::string_view needle = {}) {
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.token == token && (needle.empty() || span.text.find(needle) != std::string::npos)) {
          return true;
        }
      }
    }
  }

  return false;
}

void lispPresentation() {
  for (const auto language : {"scheme", "lisp", "lisp-like"}) {
    const std::string source = std::string(language) == "lisp"
                                 ? "(defun answer (x)\n  (if (< x 42) \"yes\" x)) ; note\n"
                                 : "(define (answer x)\n  (if (< x 42) \"yes\" x)) ; note\n";

    auto document = code(source, language);

    highlightCode(document);
    check(text(document) == source, "Lisp highlighting changed source bytes");
    check(hasToken(document, CodeToken::KEYWORD), "Lisp legacy keyword style was not projected");
    check(hasToken(document, CodeToken::NUMBER, "42"), "Lisp number style missing");
    check(hasToken(document, CodeToken::STRING, "yes"), "Lisp string style missing");
    check(hasToken(document, CodeToken::COMMENT, "note"), "Lisp comment style missing");
    check(hasToken(document, CodeToken::OPERATOR, "("), "Lisp delimiter style missing");
  }
}

void ebookCodeSpaces() {
  const std::string ascii = "(define (sqrt x)\n  (if (< x 0.001) \"small\" x)) ; note\n";

  for (const std::string_view separator : {"\xc2\xa0", "\xe2\x80\xaf"}) {
    std::string source;

    for (const auto ch : ascii) {
      if (ch == ' ') {
        source += separator;
      } else {
        source += ch;
      }
    }

    auto document = code(source, {}, true);
    auto &paragraph = std::get<Paragraph>(document.blocks.front());
    const auto split = source.find(separator) + 1;

    paragraph.spans = {span(source.substr(0, split)), span(source.substr(split))};
    highlightCode(document);
    check(text(document) == source, "Ebook code spaces changed source bytes");
    check(first(document).syntaxLanguage == "scheme", "Ebook spaces defeated candidate detection");
    check(hasToken(document, CodeToken::KEYWORD, "define"), "Ebook spaced keyword missing");
    check(hasToken(document, CodeToken::NUMBER, "0.001"), "Ebook spaced number missing");
    check(hasToken(document, CodeToken::STRING, "small"), "Ebook spaced string missing");
    check(hasToken(document, CodeToken::COMMENT, "note"), "Ebook spaced comment missing");
  }
}

void bookLanguageContext() {
  auto constants = code("MINUTES = 60\nSECONDS = MINUTES * 60\n");

  constants.title = "Learning Python";
  highlightCode(constants);
  check(first(constants).syntaxLanguage == "python" &&
          first(constants).languageSource == CodeLanguageSource::BOOK_TITLE,
        "A single book-language hint did not resolve ambiguous source");
  check(hasToken(constants, CodeToken::NUMBER, "60"), "Title-selected Python did not tokenize source");

  for (const auto source :
       {"print('Hello')\nname = input()\nprint(name)\n", "for color in ['red', 'blue']:\n    print(color)\n"}) {
    auto document = code(source);

    document.title = "A Python Guide";
    highlightCode(document);
    check(first(document).syntaxLanguage == "python" && hasToken(document, CodeToken::STRING),
          "Python calls or loops without def/import were left plain");
  }

  for (const auto &[title, expected, source] : std::vector<std::tuple<std::string, std::string, std::string>>{
         {"Command-Line Rust", "rust", "let answer = build(42);\n"},
         {"Large-Scale C++", "cpp", "auto answer = build(42);\n"},
         {"Concurrency in C#", "csharp", "var answer = Build(42);\n"},
         {"Programming in D", "d", "auto answer = build(42);\n"},
         {"The Art of Assembly", "asm", "mov rax, 42\n"},
         {"A Ruby Guide", "ruby", "answer = build(42)\n"}}) {
    auto document = code(source);

    document.title = title;
    highlightCode(document);
    check(first(document).syntaxLanguage == expected, "Book context is not generic across languages");
  }

  auto mixed = code("draw(item)\n");

  mixed.title = "Python and Rust Examples";
  highlightCode(mixed);
  check(first(mixed).syntaxLanguage != "python" && first(mixed).syntaxLanguage != "rust",
        "A multi-language title forced a single weak default");

  auto prose = code("This example explains how to use the application.\nNo source code follows.\n");

  prose.title = "Learning Python";
  highlightCode(prose);
  check(first(prose).syntaxLanguage == "plain", "Title alone turned output/prose into Python");

  auto candidate = code("A friendly note for readers.", {}, true);

  candidate.title = "Learning Python";
  highlightCode(candidate);
  check(first(candidate).syntaxLanguage.empty(), "Book context promoted a prose candidate");

  auto anonymous = code("draw(item)\n");

  highlightCode(anonymous);
  check(first(anonymous).syntaxLanguage == "plain", "Anonymous ambiguous source was overclaimed");

  for (const auto &[source, expected] :
       std::vector<std::pair<std::string, std::string>>{{"[settings]\nwidth = 80\n", "ini"},
                                                        {"apiVersion: v1\nkind: Pod\n", "yaml"},
                                                        {"use std::io;\nfn main() {}\n", "rust"}}) {
    auto document = code(source);

    document.title = "Learning Python";
    highlightCode(document);
    check(first(document).syntaxLanguage == expected, "Book title overrode stronger block evidence");
  }

  auto css = code("body {\n  color: red;\n  font-size: 14px;\n}\n");

  css.title = "JavaScript Examples";
  highlightCode(css);
  check(first(css).syntaxLanguage == "css", "Book title overrode a CSS selector/property block");

  auto local = code("let value = 42;\n");

  Paragraph heading;

  heading.heading = 2;
  heading.spans.push_back(span("Rust"));
  local.title = "Learning Python";
  local.blocks.insert(local.blocks.begin(), heading);
  highlightCode(local);
  check(std::get<Paragraph>(local.blocks.back()).syntaxLanguage == "rust",
        "A book title overrode an explicit local language heading");

  auto markup = code("<p>Hello</p>\n");

  markup.title = "JavaScript Examples";
  highlightCode(markup);
  check(first(markup).syntaxLanguage == "html" || first(markup).syntaxLanguage == "xml" ||
          first(markup).syntaxLanguage == "markup",
        "Book title overrode a markup block");

  auto authored = code("print('hello')\n", "ruby");

  authored.title = "Learning Python";
  highlightCode(authored);
  check(first(authored).syntaxLanguage == "ruby" && first(authored).languageSource == CodeLanguageSource::AUTHOR,
        "Book context overrode author metadata");

  auto unknown = code(">>> print('hello')\nhello\n", "publisher-opaque");

  unknown.title = "Learning Python";
  highlightCode(unknown);
  check(first(unknown).syntaxLanguage == "plain" && first(unknown).languageSource == CodeLanguageSource::AUTHOR,
        "Transcript/title inference overrode unknown author metadata");

  auto independent = code("WIDTH = 42\n");

  independent.title = "Ruby Examples";
  highlightCode(independent);
  check(first(independent).syntaxLanguage == "ruby", "Context leaked from a previous Python document");
  independent.title = "Unlabelled Examples";
  highlightCode(independent);
  check(first(independent).syntaxLanguage == "plain", "A changed title retained stale language context");

  SyntaxOptions overrideLanguage;

  overrideLanguage.language = "ruby";
  highlightCode(constants, overrideLanguage);
  check(first(constants).syntaxLanguage == "ruby", "Book context overrode the user fallback");
}

void corpusDerivedLanguageEvidence() {
  auto rust = code("pub fn build() -> Result<()> { let email = \"a@example.org\"; Ok(()) }\n");

  rust.title = "Command-Line Rust";
  highlightCode(rust);
  check(first(rust).syntaxLanguage == "rust" && hasToken(rust, CodeToken::KEYWORD, "fn"),
        "An email address in Rust was misread as a Zig builtin");

  auto zig = code("const std = @import(\"std\");\npub fn main() void {}\n");

  highlightCode(zig);
  check(first(zig).syntaxLanguage == "zig", "A real Zig builtin lost its distinctive evidence");

  for (const auto source : {"mov rax, 42\nret\n", "storage equ 256\nvalue sdword -1\n"}) {
    auto assembly = code(source);

    assembly.title = "The Art of Assembly";
    highlightCode(assembly);
    check(first(assembly).syntaxLanguage == "asm" && hasToken(assembly, CodeToken::NUMBER),
          "Assembly instructions/directives lacked title-compatible source evidence");

    if (std::string_view(source).starts_with("mov")) {
      check(hasToken(assembly, CodeToken::KEYWORD, "mov"), "Assembly instruction role was lost");
    }
  }
}

void conservativeLanguageCaptions() {
  for (const auto caption : {"R", "r-", "null", "NULL", "Console", "Registry"}) {
    auto document = code("WIDTH = 42\n");

    Paragraph preceding;

    document.title = "C# Reference";
    preceding.spans.push_back(span(caption));
    document.blocks.insert(document.blocks.begin(), preceding);
    highlightCode(document);
    check(std::get<Paragraph>(document.blocks.back()).syntaxLanguage == "csharp",
          "An unmarked variable/English caption poisoned the remaining book context");
  }

  for (const auto caption : {"Language: R", "Code in R"}) {
    auto document = code("value <- 42\n");

    Paragraph preceding;

    document.title = "C# Reference";
    preceding.spans.push_back(span(caption));
    document.blocks.insert(document.blocks.begin(), preceding);
    highlightCode(document);
    check(std::get<Paragraph>(document.blocks.back()).syntaxLanguage == "r",
          "An explicit single-letter language caption was ignored");
  }

  auto cpp = code("#include <iostream>\nint main() { std::cout << 42; }\n");

  Paragraph section;

  cpp.title = "Large-Scale C++";
  section.heading = 4;
  section.spans.push_back(span("1.2.5 The Singleton Registry Example"));
  cpp.blocks.insert(cpp.blocks.begin(), section);
  highlightCode(cpp);
  check(std::get<Paragraph>(cpp.blocks.back()).syntaxLanguage == "cpp",
        "An ordinary registry section heading overrode genuine C++ source");

  auto explicitRegistry =
    code("Windows Registry Editor Version 5.00\n[HKEY_CURRENT_USER\\Software]\n\"value\"=dword:00000001\n");

  explicitRegistry.title = "Large-Scale C++";
  section.spans.front().text = "Language: Registry";
  explicitRegistry.blocks.insert(explicitRegistry.blocks.begin(), section);
  highlightCode(explicitRegistry);
  check(std::get<Paragraph>(explicitRegistry.blocks.back()).syntaxLanguage == "registry",
        "An explicit registry language label was ignored");

  auto actualHeading = code("value <- 42\n");

  Paragraph heading;

  actualHeading.title = "C# Reference";
  heading.heading = 2;
  heading.spans.push_back(span("R"));
  actualHeading.blocks.insert(actualHeading.blocks.begin(), heading);
  highlightCode(actualHeading);
  check(std::get<Paragraph>(actualHeading.blocks.back()).syntaxLanguage == "r",
        "An actual language heading lost its existing precedence");
}

void transcriptAndDiffPresentation() {
  for (const auto source : {">>> for value in range(2):\n...     print(value)\n...\n0\n1\n",
                            ">>> print('import java.util.*')\nimport java.util.*\n",
                            ">>> for value in range(2):\r\n...     print(value)\r\n...\r\n0\r\n1",
                            "9 >>> values = {str(n) for n in range(3)}\n>>> values\n{'0', '1', '2'}\n--snip--\n"}) {
    auto document = code(source);
    const auto original = text(document);

    highlightCode(document);
    check(first(document).syntaxLanguage == "python", "Python transcript was not recognized");
    check(text(document) == original, "Transcript preparation changed source bytes");
    check(hasToken(document, CodeToken::PROMPT, ">>>") && hasToken(document, CodeToken::OUTPUT),
          "Transcript prompt/output boundaries did not survive projection");
    check(hasToken(document, CodeToken::KEYWORD) || hasToken(document, CodeToken::STRING),
          "Transcript input lost Python lexical roles");

    SyntaxOptions author;

    author.mode = SyntaxMode::AUTHOR;
    highlightCode(document, author);
    check(!hasToken(document, CodeToken::PROMPT) && !hasToken(document, CodeToken::OUTPUT),
          "AUTHOR inferred transcript roles");
    highlightCode(document);
    SyntaxOptions off;

    off.mode = SyntaxMode::OFF;
    highlightCode(document, off);
    check(first(document).syntaxLanguage.empty() && !hasToken(document, CodeToken::PROMPT),
          "OFF retained transcript inference");
  }

  auto literal =
    code("message = \"\"\"header\n>>> not a session\n... literal text\n\"\"\"\nprint(message)\n", "python");

  highlightCode(literal);
  check(hasToken(literal, CodeToken::STRING, ">>>") && !hasToken(literal, CodeToken::PROMPT) &&
          !hasToken(literal, CodeToken::OUTPUT),
        "Prompt text inside a Python literal became a transcript");

  auto command = code("C:\\Temp>python -m black --diff sample.py\n");

  command.title = "Learning Python";
  highlightCode(command);
  check(first(command).syntaxLanguage == "batch" && hasToken(command, CodeToken::PROMPT) &&
          hasToken(command, CodeToken::FUNCTION, "python"),
        "A Windows console command was confused with the book language");
  const std::string diff = "C:\\Temp>python -m black --diff sample.py\n--- sample.py\n+++ sample.py\n"
                           "@@ -1 +1 @@\n-old = 1\n+new = 2\n";

  auto mixed = code(diff);

  mixed.title = "Learning Python";
  highlightCode(mixed);
  check(first(mixed).syntaxLanguage == "diff", "Mixed console/diff block was not recognized");
  check(text(mixed) == diff && hasToken(mixed, CodeToken::PROMPT) && hasToken(mixed, CodeToken::DIFF_HEADER, "---") &&
          hasToken(mixed, CodeToken::DIFF_REMOVED, "-old") && hasToken(mixed, CodeToken::DIFF_ADDED, "+new"),
        "Diff headers, additions, removals or source preservation failed");
}

void concurrentInitialization() {
  constexpr int WORKERS = 4;
  std::barrier start(WORKERS);
  std::atomic<bool> success{true};

  {
    std::vector<std::jthread> workers;

    for (int index = 0; index < WORKERS; ++index) {
      workers.emplace_back([&, index] {
        start.arrive_and_wait();

        try {
          const char *languages[] = {"cpp", "python", "sql", "scheme"};

          for (int repeat = 0; repeat < 10; ++repeat) {
            auto document = code("name = 42;", languages[index]);

            highlightCode(document);

            if (text(document) != "name = 42;" || first(document).syntaxLanguage != languages[index]) {
              success = false;
            }
          }
        } catch (const std::exception &) {
          success = false;
        }
      });
    }
  }

  check(success, "Independent first-call lexer instances failed concurrently");
}

void adapterBoundaries() {
  using reader::syntax::LexerDocument;
  LexerDocument empty({});
  char bytes[4]{1, 1, 1, 1};

  empty.GetCharRange(bytes, -1, 4);
  check(std::all_of(std::begin(bytes), std::end(bytes),
                    [](char ch) {
                      return ch == 0;
                    }),
        "Out-of-range reads were not padded safely");
  check(empty.Length() == 0 && empty.StyleAt(-1) == 0 && empty.StyleAt(4) == 0, "Empty adapter bounds failed");
  check(empty.LineStart(-1) == 0 && empty.LineStart(100) == 0 && empty.GetRelativePosition(0, 1) == -1,
        "Empty adapter positions failed");
  empty.StartStyling(0);
  check(!empty.SetStyleFor(2, 1), "Empty adapter accepted out-of-range styles");
  LexerDocument lines("a\r\nb\n");

  check(lines.LineFromPosition(2) == 0 && lines.LineFromPosition(3) == 1 && lines.LineFromPosition(5) == 2,
        "CRLF line positions wrong");
  check(lines.LineEnd(0) == 1 && lines.LineEnd(1) == 4 && lines.LineEnd(2) == 5, "CRLF line ends wrong");
  lines.StartStyling(-1);
  check(!lines.SetStyleFor(1, 2), "Negative style start accepted");
  lines.StartStyling(4);
  check(!lines.SetStyleFor(2, 2), "Styles extended beyond the source buffer");
  lines.StartStyling(0);
  check(lines.SetStyleFor(5, 2) && lines.StyleAt(4) == 2, "Valid style sink failed");
  const std::string utf8 = "A\xc3\xa9\xf0\x9f\x98\x80Z";
  LexerDocument unicode(utf8);
  Sci_Position width{};

  check(unicode.GetCharacterAndWidth(3, &width) == 0x1f600 && width == 4, "Four-byte UTF8 scalar decoded incorrectly");
  check(unicode.GetRelativePosition(1, 1) == 3 && unicode.GetRelativePosition(3, 1) == 7 &&
          unicode.GetRelativePosition(7, -1) == 3,
        "UTF8 relative positions wrong");
  LexerDocument malformed("x\xe2\x82");

  check(malformed.GetCharacterAndWidth(1, &width) == 0xe2 && width == 1, "Truncated UTF8 was read beyond its extent");
  check(malformed.GetCharacterAndWidth(9, &width) == 0 && width == 1,
        "Outside UTF8 position did not return the sentinel");
}

void catalogue() {
  check(codeLanguages().size() >= 100, "Broad lexical catalogue missing");
  check(canonicalCodeLanguage("C++") == "cpp", "C++ alias missing");
  check(canonicalCodeLanguage("C#") == "csharp", "C# alias missing");
  check(canonicalCodeLanguage("language-python3") == "python", "Python metadata alias missing");
  check(canonicalCodeLanguage("assembly") == "asm", "Assembly alias missing");
  check(canonicalCodeLanguage("ini") == "ini", "Real-book INI metadata unsupported");
  check(canonicalCodeLanguage("racket") == "scheme", "Racket family alias missing");
  check(canonicalCodeLanguage("unknown-meaningless-language").empty(), "Unsupported alias accepted");

  for (const auto name : {"kotlin", "swift", "scala", "elixir", "clojure", "php", "groovy", "solidity", "dockerfile",
                          "vue", "svelte", "c-like", "ml-like", "lisp-like", "shell-like", "markup", "plain"}) {
    check(!canonicalCodeLanguage(name).empty(), "Common language/family profile missing");
  }

  for (const auto language : codeLanguages()) {
    std::cout << "catalogue " << language.name << std::endl;
    auto document = code("name = 42;\n// example\n", std::string(language.name));

    highlightCode(document);
    check(first(document).syntaxLanguage == language.name, "Explicit catalogue mode not usable");
    check(text(document) == "name = 42;\n// example\n", "Catalogue lexer changed source characters");

    for (const auto source : {"name = 42; // no final line separator", "name = 42;\r", ""}) {
      auto withoutLf = code(source, std::string(language.name));

      highlightCode(withoutLf);
      check(text(withoutLf) == source, "Lexer EOF normalization leaked into source text");
    }
  }
}

void authorTokens() {
  check(authoredCodeToken("token keyword") == CodeToken::KEYWORD, "Prism keyword class missing");
  check(authoredCodeToken("hljs-string") == CodeToken::STRING, "Highlight.js class missing");
  check(authoredCodeToken("gp") == CodeToken::PROMPT, "Pygments prompt class missing");
  check(authoredCodeToken("go") == CodeToken::OUTPUT, "Pygments output class missing");
  check(authoredCodeToken("ordinary-layout-class") == CodeToken::NONE, "Unknown CSS class guessed a role");

  auto document = code("return", "cpp");
  auto &original = std::get<Paragraph>(document.blocks[0]).spans[0];

  original.authoredToken = CodeToken::STRING;
  highlightCode(document);
  check(hasToken(document, CodeToken::STRING, "return"), "Lexer overrode the author's token role");
  check(first(document).languageSource == CodeLanguageSource::AUTHOR, "Author language provenance missing");

  SyntaxOptions off;

  off.mode = SyntaxMode::OFF;
  highlightCode(document, off);
  check(!hasToken(document, CodeToken::STRING), "OFF retained effective syntax colors");
  check(first(document).spans[0].authoredToken == CodeToken::STRING, "OFF destroyed source token annotation");
  highlightCode(document);
  check(hasToken(document, CodeToken::STRING, "return"), "AUTO did not restore author annotation");
}

void commonLanguages() {
  struct Example {
    const char *language;
    const char *source;
  };

  const Example examples[] = {
    {"ada", "with Ada.Text_IO;\nprocedure Example is begin null; end Example;"},
    {"pascal", "program Example;\nbegin writeln(42); end."},
    {"fortran", "program example\nimplicit none\nprint *, 42\nend program example"},
    {"perl", "use strict;\nmy $answer = 42;\nprint $answer;"},
    {"fsharp", "let answer = 42\nprintfn \"%d\" answer"},
    {"r", "library(stats)\nx <- data.frame(answer=42)"},
    {"julia", "function answer()\n println(42)\nend"},
    {"css", "body { color: red; font-size: 12px; }"},

    {"cpp", "#include <iostream>\nconstexpr int answer = 42;\nstd::cout << answer;"},
    {"c", "#include <stdio.h>\nint main(void) { return 0; }"},
    {"csharp", "using System;\nConsole.WriteLine(42);"},
    {"java", "import java.util.List;\nSystem.out.println(42);"},
    {"javascript", "const answer = 42;\nconsole.log(answer);"},
    {"typescript", "interface Point { x: number; }\nconst p: Point = {x: 42};"},
    {"python", "def answer():\n    return 42\n"},
    {"ruby", "require 'set'\ndef answer\n  puts 42\nend"},
    {"go", "package main\nfunc main() { fmt.Println(42) }"},
    {"rust", "fn answer() -> i32 {\n let mut value = 42; value\n}"},
    {"lua", "local function answer()\n return 42\nend"},
    {"powershell", "$answer = 42\nWrite-Host $answer"},
    {"bash", "#!/bin/bash\nexport ANSWER=42\necho $ANSWER"},
    {"sql", "SELECT name FROM people WHERE id = 42;"},
    {"xml", "<?xml version=\"1.0\"?><book><title>Example</title></book>"},
    {"html", "<!doctype html><html><div>Example</div></html>"},
    {"ocaml", "let rec factorial n =\n match n with 0 -> 1 | n -> n * factorial (n-1)"},
    {"scheme", "(define (answer)\n  (+ 40 2))"},
    {"kotlin", "fun main() {\n val answer = 42\n println(answer)\n}"},
    {"swift", "import Foundation\nfunc answer() -> String { return \"42\" }"},
    {"scala", "object Main extends App {\n def answer = 42\n}"},
    {"elixir", "defmodule Example do\n def answer, do: 42\nend"},
    {"clojure", "(ns example)\n(defn answer [] (+ 40 2))"},
    {"solidity", "pragma solidity ^0.8.0;\ncontract Example { address owner; }"},
    {"dockerfile", "FROM alpine:3\nWORKDIR /app\nRUN echo hello"},
    {"json", "{\"answer\": 42, \"enabled\": true}"},
  };

  for (const auto &example : examples) {
    auto document = code(example.source);

    highlightCode(document);

    if (first(document).syntaxLanguage != example.language) {
      throw std::runtime_error(std::string("Wrong content detection: expected ") + example.language + ", got " +
                               first(document).syntaxLanguage);
    }

    check(text(document) == example.source, "Language detection changed text");
    check(first(document).languageSource == CodeLanguageSource::CONTENT, "Distinctive content source missing");
  }

  auto cpp = code("constexpr int answer = 42;\n// a comment\nconst char *s = \"value\";", "cpp");

  highlightCode(cpp);
  check(hasToken(cpp, CodeToken::KEYWORD, "constexpr"), "C++ keyword list was not supplied");
  check(hasToken(cpp, CodeToken::NUMBER, "42"), "Numeric semantic style missing");
  check(hasToken(cpp, CodeToken::STRING, "value"), "String semantic style missing");
  check(hasToken(cpp, CodeToken::COMMENT, "comment"), "Comment semantic style missing");
}

void precedenceAndFamilies() {
  auto document = code("def example():\n  return 1", "ruby");

  Paragraph heading;

  heading.heading = 2;
  heading.spans.push_back(span("Python examples"));
  document.blocks.insert(document.blocks.begin(), heading);
  SyntaxOptions options;

  options.language = "csharp";
  highlightCode(document, options);
  check(std::get<Paragraph>(document.blocks[1]).syntaxLanguage == "ruby", "Author language lost to override");

  std::get<Paragraph>(document.blocks[1]).codeLanguage.clear();
  highlightCode(document, options);
  check(std::get<Paragraph>(document.blocks[1]).syntaxLanguage == "csharp", "Override lost to heading");
  options.language.clear();
  highlightCode(document, options);
  check(std::get<Paragraph>(document.blocks[1]).syntaxLanguage == "python", "Heading not used before content");
  check(std::get<Paragraph>(document.blocks[1]).languageSource == CodeLanguageSource::HEADING,
        "Heading source missing");

  auto ambiguous = code("thing(value);\nother(value);");

  highlightCode(ambiguous);
  check(first(ambiguous).syntaxLanguage == "c-like", "Ambiguous C-like syntax overidentified");

  auto ml = code("let f = fun x -> x + 1");

  highlightCode(ml);
  check(first(ml).syntaxLanguage == "ml-like", "ML family fallback missing");
}

void candidatesAndGroups() {
  auto prose = code("An example of ordinary prose.\nThis is another sentence.\nA final sentence.", {}, true);

  highlightCode(prose);
  check(first(prose).syntaxLanguage.empty(), "Ordinary prose candidate was colored as code");

  auto keywordProse = code("Return to the caller.\nClass documentation follows.\nA final explanation.", {}, true);

  highlightCode(keywordProse);
  check(first(keywordProse).syntaxLanguage.empty(), "English starter words alone made prose a code region");

  auto sicp = code("(controller\n (assign continue (label fib-done))", {}, true);

  Paragraph continuation;

  continuation.codeGroup = 1;
  continuation.codeCandidate = true;
  continuation.spans.push_back(span(" (save continue)\n (goto (reg continue)))"));
  sicp.blocks.push_back(std::move(continuation));
  highlightCode(sicp);
  check(first(sicp).syntaxLanguage == "scheme", "Controller DSL did not get Lisp lexical profile");
  check(std::get<Paragraph>(sicp.blocks[1]).syntaxLanguage == "scheme", "Shared code group lost after TT boundary");
  check(hasToken(sicp, CodeToken::TEXT, "save"), "Unmarked instruction text did not receive a code role");

  auto multiline = code("/* first line", "cpp");

  Paragraph tail;

  tail.codeGroup = 1;
  tail.codeLanguage = "cpp";
  tail.preformatted = true;
  tail.spans.push_back(span("still comment */ return 42;"));
  multiline.blocks.push_back(std::move(tail));
  highlightCode(multiline);
  check(hasToken(multiline, CodeToken::COMMENT, "still comment"), "Lex state lost across paragraphs");
  check(hasToken(multiline, CodeToken::KEYWORD, "return"), "Lex state did not exit multiline comment");
}

void conservativeContext() {
  for (const bool actualHeading : {false, true}) {
    auto document = code("(compress (decompress (arccosine x)))");

    Paragraph prose;

    prose.spans.push_back(span("We make a new procedure here."));
    prose.heading = actualHeading ? 2 : 0;
    document.blocks.insert(document.blocks.begin(), prose);
    highlightCode(document);

    const auto &example = std::get<Paragraph>(document.blocks[1]);

    check(example.syntaxLanguage == "lisp-like" && example.languageSource == CodeLanguageSource::FAMILY,
          "An ordinary make word poisoned a Lisp example's language context");
  }

  auto explicitCaption = code("value = 42");

  Paragraph label;

  label.spans.push_back(span("Language: Python"));
  explicitCaption.blocks.insert(explicitCaption.blocks.begin(), label);
  highlightCode(explicitCaption);

  const auto &labeled = std::get<Paragraph>(explicitCaption.blocks[1]);

  check(labeled.syntaxLanguage == "python" && labeled.languageSource == CodeLanguageSource::HEADING,
        "Explicit language caption lost precedence over content fallback");

  auto structural = code("(compress (decompress (arccosine x)))");

  highlightCode(structural);
  check(first(structural).syntaxLanguage == "lisp-like" &&
          first(structural).languageSource == CodeLanguageSource::FAMILY,
        "Weak rare-keyword votes overrode a clear parenthesized language family");
}

void runBudget() {
  auto document = code("return 1;", "cpp");

  Paragraph separator;

  separator.spans.push_back(span("Ordinary prose between examples."));
  document.blocks.push_back(separator);

  auto dense = code("1+2+3+4+5+6+7+8+9+10;", "cpp");
  auto &denseBlock = std::get<Paragraph>(dense.blocks[0]);

  denseBlock.codeGroup = 2;
  document.blocks.push_back(denseBlock);

  auto last = code("return 42;", "cpp");

  std::get<Paragraph>(last.blocks[0]).codeGroup = 3;
  document.blocks.push_back(last.blocks[0]);

  const auto original = text(document);

  SyntaxOptions options;

  options.maxTokenRuns = 6;
  highlightCode(document, options);
  check(!std::get<Paragraph>(document.blocks[0]).syntaxLanguage.empty(), "First fitting region did not use the budget");
  check(std::get<Paragraph>(document.blocks[2]).syntaxLanguage.empty(),
        "Dense region was partially published after budget exhaustion");
  check(std::get<Paragraph>(document.blocks[3]).syntaxLanguage.empty(), "Later region ignored exhausted global budget");
  check(text(document) == original, "Global token limit changed text");

  auto grouped = code("return 1;", "cpp");

  Paragraph second;

  second.codeGroup = 1;
  second.codeLanguage = "cpp";
  second.spans.push_back(span("return 2;"));
  grouped.blocks.push_back(second);
  options.maxTokenRuns = 6;
  highlightCode(grouped, options);
  check(first(grouped).syntaxLanguage.empty() && std::get<Paragraph>(grouped.blocks[1]).syntaxLanguage.empty(),
        "Token cap published a prefix of a multi-paragraph group");
}

void annotationBudget() {
  auto document = code("1+2+3+4+5+6+7+8;", "cpp");
  auto &paragraph = std::get<Paragraph>(document.blocks[0]);

  paragraph.spans[0].link.assign(4096, 'x');

  const auto original = text(document);
  const auto originalLink = paragraph.spans[0].link;

  SyntaxOptions options;

  options.maxAnnotationBytes = 8192;
  highlightCode(document, options);
  check(first(document).syntaxLanguage.empty(), "URI metadata amplification exceeded its charge budget");
  check(first(document).spans.size() == 1 && first(document).spans[0].link == originalLink &&
          text(document) == original,
        "URI amplification fallback partially replaced source spans");
}

void exactAnnotationBounds() {
  auto input = code("identifier", "cpp");
  auto &paragraph = std::get<Paragraph>(input.blocks[0]);

  paragraph.spans[0].link = "local#target";

  const auto charge = sizeof(Span) + paragraph.spans[0].text.size() + paragraph.spans[0].link.size();

  SyntaxOptions options;

  options.maxAnnotationBytes = charge;
  options.maxTokenRuns = 1;

  auto exact = input;

  highlightCode(exact, options);
  check(first(exact).syntaxLanguage == "cpp", "Exact-fit annotation budget rejected a valid region");
  --options.maxAnnotationBytes;

  auto shortByOne = input;

  highlightCode(shortByOne, options);
  check(first(shortByOne).syntaxLanguage.empty() && text(shortByOne) == text(input),
        "One-byte-short annotation budget partially published a region");
  options.maxAnnotationBytes = std::numeric_limits<std::size_t>::max();

  auto maximum = input;

  highlightCode(maximum, options);
  check(first(maximum).syntaxLanguage == "cpp", "Maximum byte budget overflowed its accounting");
  options.maxBlockBytes = static_cast<std::size_t>(std::numeric_limits<Sci_Position>::max());

  try {
    highlightCode(maximum, options);
    throw std::runtime_error("No headroom reserved for private lexer terminator");
  } catch (const ReaderError &) {
  }
}

void splitUnicode() {
  auto document = code("const char *s = \"", "cpp");
  auto &paragraph = std::get<Paragraph>(document.blocks[0]);

  Span firstByte = span("\xe4");

  firstByte.bold = true;
  firstByte.link = "section#unicode";
  paragraph.spans.push_back(firstByte);
  firstByte.text = "\xb8\x96\xcc\x81\";";
  firstByte.italic = true;
  paragraph.spans.push_back(firstByte);

  const auto original = text(document);

  highlightCode(document);
  check(text(document) == original, "UTF8 split between source spans lost bytes");

  for (const auto &span : first(document).spans) {
    if (span.text.find('\xe4') != std::string::npos) {
      check(span.bold && !span.italic && span.link == "section#unicode", "First-byte source style changed");
    }

    if (span.text.find('\xb8') != std::string::npos) {
      check(span.bold && span.italic && span.link == "section#unicode", "Continuation-byte source style changed");
    }
  }
}

void kotlinQuotedSqlSelection() {
  const std::string source = "@Dao interface MyDao {\n  @Query(\"SELECT * FROM somedata_table\")\n"
                             "  fun getData(): Flow<List<SomeData>>\n}\n";
  auto document = code(source);
  document.title = "Kotlin Coroutines";

  highlightCode(document);
  check(text(document) == source && first(document).syntaxLanguage == "kotlin" &&
          hasToken(document, CodeToken::STRING, "SELECT * FROM"),
        "Quoted SQL changed Kotlin language selection or string highlighting");

  for (const auto quoted : {"val q = \"SELECT * FROM x\"\nfun getData() = 1\n",
                            "val q = \"escaped \\\" SELECT * FROM x\"\nfun getData() = 1\n",
                            "val q = \"\"\"SELECT * FROM x\"\"\"\nfun getData() = 1\n"}) {
    auto sample = code(quoted);

    sample.title = "Kotlin Coroutines";
    highlightCode(sample);
    check(first(sample).syntaxLanguage == "kotlin", "Quoted SQL selected SQL language");
  }

  auto sql = code("SELECT 'example' FROM records;\n");

  highlightCode(sql);
  check(first(sql).syntaxLanguage == "sql", "Real SQL was not detected");

  for (const auto source :
       {"-- user's query\nSELECT id FROM records;\n", "/* user's query */\nSELECT id FROM records;\n",
        "SELECT 'user''s value' FROM records;\n"}) {
    auto sample = code(source);

    sample.title = "Kotlin Coroutines";
    highlightCode(sample);
    check(first(sample).syntaxLanguage == "sql" && first(sample).languageSource == CodeLanguageSource::CONTENT,
          "SQL comments or quoted literals hid a real query");
  }

  auto backslashSql = code("SELECT '\\' FROM records;\n");

  backslashSql.title = "Kotlin Coroutines";
  highlightCode(backslashSql);
  check(first(backslashSql).syntaxLanguage == "sql" &&
          first(backslashSql).languageSource == CodeLanguageSource::CONTENT,
        "Backslash hid SQL single-quote boundary");

  auto quotedIdentifier = code("SELECT \"\\\" FROM records;\n");

  quotedIdentifier.title = "Kotlin Coroutines";
  highlightCode(quotedIdentifier);
  check(first(quotedIdentifier).syntaxLanguage == "sql" &&
          first(quotedIdentifier).languageSource == CodeLanguageSource::CONTENT,
        "Backslash hid SQL quoted-identifier boundary");

  auto incomplete = code("val q = \"SELECT FROM incomplete\nfun getData() = 1\n");

  incomplete.title = "Kotlin Coroutines";
  highlightCode(incomplete);
  check(first(incomplete).syntaxLanguage != "sql", "Unterminated string selected SQL");
}

void kotlinIdentifierClassification() {
  auto document = code("fun getData(): Flow<List<SomeData>> = value\n", "kotlin");

  highlightCode(document);
  check(!hasToken(document, CodeToken::TYPE, "getData") && !hasToken(document, CodeToken::TYPE, "value"),
        "Kotlin identifiers were all classified as types");
}

void pygmentsAnnotations() {
  check(authoredCodeToken("nd") == CodeToken::ATTRIBUTE, "Pygments decorator class missing");

  auto document = code("@Query", "kotlin");

  std::get<Paragraph>(document.blocks[0]).spans[0].authoredToken = authoredCodeToken("nd");
  highlightCode(document);
  check(hasToken(document, CodeToken::ATTRIBUTE, "@Query"), "Lexer overrode decorator annotation");
}

void kotlinNumericLiterals() {
  const std::string source = "val a = 100_000\nval b = 1000L\nval c = 0xCA_FE\n"
                             "val d = 0b1010_0011\nval e = 1_000.25_5\n"
                             "val s = \"100_000\" // 100_000\n";
  auto document = code(source, "kotlin");
  highlightCode(document);
  check(text(document) == source, "Kotlin highlighting changed source text");

  const auto roleAt = [](const Document &doc, std::size_t offset) {
    for (const auto &span : first(doc).spans) {
      if (offset < span.text.size()) {
        return span.token;
      }
      offset -= span.text.size();
    }
    throw std::runtime_error("Token offset outside source");
  };
  const auto checkRange = [&](const Document &doc, std::size_t start, std::size_t length, CodeToken expected) {
    for (std::size_t index = start; index < start + length; ++index) {
      check(roleAt(doc, index) == expected, "Numeric literal or surrounding token has wrong byte style");
    }
  };

  for (const std::string_view literal : {"100_000", "1000L", "0xCA_FE", "0b1010_0011", "1_000.25_5"}) {
    checkRange(document, source.find(literal), literal.size(), CodeToken::NUMBER);
  }
  const auto stringStart = source.find("\"100_000\"");
  const auto commentStart = source.find("// 100_000");
  checkRange(document, stringStart, std::string_view("\"100_000\"").size(), CodeToken::STRING);
  checkRange(document, commentStart, std::string_view("// 100_000").size(), CodeToken::COMMENT);

  const std::string cppSource = "auto n = 1'000; auto custom = 100_000;\n";
  auto cpp = code(cppSource, "cpp");
  highlightCode(cpp);
  check(text(cpp) == cppSource, "C++ highlighting changed source text");
  checkRange(cpp, cppSource.find("1'000"), 5, CodeToken::NUMBER);
  checkRange(cpp, cppSource.find("100_000"), 7, CodeToken::TEXT);
}

void sourcePreservationAndLimits() {
  auto document = code("const char *", "cpp");
  auto &paragraph = std::get<Paragraph>(document.blocks[0]);

  Span unicode = span("name = \"世界e\xcc\x81\"; // comment");

  unicode.bold = true;
  unicode.italic = true;
  unicode.underline = true;
  unicode.link = "section#note";
  paragraph.spans.push_back(unicode);
  document.anchors["section#note"] = 0;
  document.resources.emplace("picture", Resource{{1, 2, 3}, "image/example"});

  const auto original = text(document);

  highlightCode(document);
  check(text(document) == original, "Unicode/link source characters changed");
  check(document.anchors.at("section#note") == 0 &&
          document.resources.at("picture").bytes == std::vector<std::uint8_t>({1, 2, 3}),
        "Anchors/resources changed");

  for (const auto &span : first(document).spans) {
    if (!span.link.empty()) {
      check(span.bold && span.italic && span.underline && span.link == "section#note",
            "Authored link/style lost while splitting tokens");
    }
  }

  const auto spanCount = first(document).spans.size();

  highlightCode(document);
  check(text(document) == original && first(document).spans.size() == spanCount, "Repeated AUTO was not idempotent");
  SyntaxOptions limited;

  limited.maxBlockBytes = 8;
  highlightCode(document, limited);
  check(first(document).syntaxLanguage.empty() && !hasToken(document, CodeToken::KEYWORD),
        "Oversized block retained computed tokens");
  check(text(document) == original, "Limit fallback changed source");

  SyntaxOptions author;

  author.mode = SyntaxMode::AUTHOR;
  highlightCode(document, author);
  check(!hasToken(document, CodeToken::KEYWORD), "AUTHOR mode inferred keyword roles");

  for (const auto invalid : {"bogus-language", "unknown"}) {
    SyntaxOptions options;

    options.language = invalid;

    try {
      highlightCode(document, options);
      throw std::runtime_error("Invalid override accepted");
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT, "Wrong syntax-option failure");
    }
  }

  SyntaxOptions zero;

  zero.maxProbeBytes = 0;

  try {
    highlightCode(document, zero);
    throw std::runtime_error("Zero probe bound accepted");
  } catch (const ReaderError &) {
  }
}
} // namespace

int main() {
#ifdef _MSC_VER
  _set_error_mode(_OUT_TO_STDERR);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
  try {
    concurrentInitialization();
    adapterBoundaries();
    catalogue();
    bookLanguageContext();
    conservativeLanguageCaptions();
    corpusDerivedLanguageEvidence();
    transcriptAndDiffPresentation();
    lispPresentation();
    ebookCodeSpaces();
    authorTokens();
    commonLanguages();
    kotlinQuotedSqlSelection();
    kotlinIdentifierClassification();
    pygmentsAnnotations();
    kotlinNumericLiterals();
    precedenceAndFamilies();
    candidatesAndGroups();
    sourcePreservationAndLimits();
    conservativeContext();
    runBudget();
    annotationBudget();
    splitUnicode();
    exactAnnotationBounds();
    std::cout << "syntax: catalogue, metadata, heuristics, families, Unicode ownership and bounds passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
