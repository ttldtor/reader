// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "registry.hpp"
#include "transcript.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace reader::syntax {
namespace {
struct Alias {
  std::string_view name;
  std::string_view canonical;
};

#include "catalogue.inc"

char lower(char value) noexcept {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}

bool identifier(char value) noexcept {
  const auto ch = lower(value);

  return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
}

bool separator(char value) noexcept {
  return value == ' ' || value == '\t' || value == '_' || value == '-';
}

bool equalName(std::string_view left, std::string_view right) noexcept {
  std::size_t a{}, b{};

  for (;;) {
    while (a < left.size() && separator(left[a])) {
      ++a;
    }

    while (b < right.size() && separator(right[b])) {
      ++b;
    }

    if (a == left.size() || b == right.size()) {
      return a == left.size() && b == right.size();
    }

    if (lower(left[a++]) != lower(right[b++])) {
      return false;
    }
  }
}

bool contains(std::string_view text, std::string_view part) noexcept {
  if (part.size() > text.size()) {
    return false;
  }

  for (std::size_t index = 0; index + part.size() <= text.size(); ++index) {
    bool equal = true;

    for (std::size_t offset = 0; offset < part.size(); ++offset) {
      if (lower(text[index + offset]) != lower(part[offset])) {
        equal = false;

        break;
      }
    }

    if (equal) {
      return true;
    }
  }

  return false;
}

bool word(std::string_view text, std::string_view part) noexcept {
  if (part.empty() || part.size() > text.size()) {
    return false;
  }

  for (std::size_t index = 0; index + part.size() <= text.size(); ++index) {
    if ((index != 0 && identifier(text[index - 1])) ||
        (index + part.size() < text.size() && identifier(text[index + part.size()]))) {
      continue;
    }

    bool equal = true;

    for (std::size_t offset = 0; offset < part.size(); ++offset) {
      equal = equal && lower(text[index + offset]) == lower(part[offset]);
    }

    if (equal) {
      return true;
    }
  }

  return false;
}

std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && static_cast<unsigned char>(text.front()) <= ' ') {
    text.remove_prefix(1);
  }

  while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') {
    text.remove_suffix(1);
  }

  return text;
}

bool startsFold(std::string_view text, std::string_view prefix) noexcept {
  if (text.size() < prefix.size()) {
    return false;
  }

  for (std::size_t index = 0; index < prefix.size(); ++index) {
    if (lower(text[index]) != lower(prefix[index])) {
      return false;
    }
  }

  return true;
}

const LanguageRecord *captionLanguage(std::string_view caption) noexcept {
  caption = trim(caption);

  if (caption.ends_with(':')) {
    caption.remove_suffix(1);
    caption = trim(caption);
  }

  if (const auto exact = findLanguage(caption)) {
    return exact;
  }

  constexpr std::string_view MARKERS[] = {"language:", "code in ", "example in ", "examples in "};

  for (const auto marker : MARKERS) {
    if (startsFold(caption, marker)) {
      return findLanguage(trim(caption.substr(marker.size())));
    }
  }

  return nullptr;
}

bool ambiguousHeadingWord(std::string_view name) noexcept {
  constexpr std::string_view WORDS[] = {"make",    "basic", "text", "txt", "null", "none",    "node",
                                        "console", "go",    "as",   "lot", "gap",  "registry"};

  return std::ranges::any_of(WORDS, [&](std::string_view word) {
    return equalName(name, word);
  });
}

bool parenthesizedCode(std::string_view text) noexcept {
  text = trim(text);

  while (text.starts_with("\xc2\xa0")) {
    text.remove_prefix(2);
    text = trim(text);
  }

  if (text.starts_with("'(")) {
    text.remove_prefix(1);
  }

  if (!text.starts_with('(') || text.find_first_of("{},") != std::string_view::npos) {
    return false;
  }

  // A Lisp call has a whitespace-delimited head. This excludes ordinary C
  // casts such as (int)function(value), despite their leading parentheses.
  const auto headEnd = text.find_first_of(" \t\r\n)", 1);

  return headEnd != std::string_view::npos && text[headEnd] != ')' && std::count(text.begin(), text.end(), '(') >= 2 &&
         text.find(')') != std::string_view::npos;
}

const LanguageRecord *headingLanguage(std::string_view heading) noexcept {
  if (const auto exact = captionLanguage(heading)) {
    return exact;
  }

  // Short extensions and single-letter names are too ambiguous in ordinary headings.
  for (const auto &language : LANGUAGE_RECORDS) {
    if (language.name.size() >= 3 && !language.name.ends_with("-like") && language.name != "plain" &&
        !ambiguousHeadingWord(language.name) && word(heading, language.name)) {
      return &language;
    }
  }

  for (const auto &alias : LANGUAGE_ALIASES) {
    if ((alias.name.size() >= 3 || alias.name == "c#" || alias.name == "f#") && !ambiguousHeadingWord(alias.name) &&
        word(heading, alias.name)) {
      return findLanguage(alias.canonical);
    }
  }

  if (contains(heading, "c language") || contains(heading, "c programming")) {
    return findLanguage("c");
  }

  if (contains(heading, "go language")) {
    return findLanguage("go");
  }

  return nullptr;
}

std::size_t codeLines(std::string_view text) noexcept {
  constexpr std::string_view STARTERS[] = {
    "def",   "class",  "struct", "enum",    "int",    "void",   "bool",   "const", "let",     "var",  "val",
    "fun",   "fn",     "public", "private", "using",  "return", "import", "from",  "package", "func", "function",
    "local", "select", "create", "match",   "module", "open",   "type",   "data",  "if",      "for",  "while"};
  std::size_t count{};

  while (!text.empty()) {
    const auto newline = text.find('\n');
    const auto line = trim(text.substr(0, newline));

    if (!line.empty()) {
      bool shaped = line.front() == '(' || line.front() == '{' || line.front() == '}' || line.starts_with("//") ||
                    line.starts_with("/*") || line.starts_with("#!") || line.starts_with("$ ") ||
                    line.starts_with("#include") || line.starts_with("#define");

      for (const auto starter : STARTERS) {
        if (line.size() > starter.size() && word(line.substr(0, starter.size() + 1), starter)) {
          shaped = true;
        }
      }

      if (!shaped && (line.ends_with(';') || line.find(" = ") != std::string_view::npos ||
                      line.find(" := ") != std::string_view::npos)) {
        const auto firstSpace = line.find(' ');

        shaped = firstSpace != std::string_view::npos && firstSpace <= 32 &&
                 line.substr(0, firstSpace)
                     .find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$[]") ==
                   std::string_view::npos;
      }

      count += shaped;
    }

    if (newline == std::string_view::npos) {
      break;
    }

    text.remove_prefix(newline + 1);
  }

  return count;
}

const LanguageRecord *formatLanguage(std::string_view text) noexcept {
  const auto transcript = transcriptKind(text);

  if (transcript == PromptKind::PYTHON) {
    return findLanguage("python");
  }

  if (unifiedDiff(text)) {
    return findLanguage("diff");
  }

  if (transcript == PromptKind::WINDOWS) {
    return findLanguage("batch");
  }

  if (transcript == PromptKind::POWERSHELL) {
    return findLanguage("powershell");
  }

  if (transcript == PromptKind::SHELL) {
    return findLanguage("console");
  }

  const auto stripped = trim(text);
  const auto firstEnd = stripped.find('\n');
  const auto first = trim(stripped.substr(0, firstEnd));

  if (first.starts_with('[') && first.ends_with(']') && first.find('=') == std::string_view::npos &&
      stripped.find('=') != std::string_view::npos) {
    return findLanguage("ini");
  }

  if (((startsFold(first, "apiversion:") || startsFold(first, "kind:")) && contains(text, "apiversion:") &&
       contains(text, "kind:")) ||
      (stripped.starts_with("---\n") && text.find(": ") != std::string_view::npos)) {
    return findLanguage("yaml");
  }

  const auto brace = stripped.find('{');

  if (brace != std::string_view::npos) {
    const auto selector = trim(stripped.substr(0, brace));

    bool styledSelector =
      selector.starts_with('.') || selector.starts_with('#') || selector.starts_with(':') || selector.starts_with('*');
    constexpr std::string_view HTML_SELECTORS[] = {"html", "body", "p",  "div", "span",  "a",  "h1",
                                                   "h2",   "h3",   "ul", "li",  "table", "td", "nav"};

    for (const auto name : HTML_SELECTORS) {
      styledSelector =
        styledSelector || (selector.starts_with(name) && word(selector.substr(0, name.size() + 1), name));
    }

    const auto colon = stripped.find(':', brace + 1);

    if (styledSelector && selector.find_first_of("=(") == std::string_view::npos && colon != std::string_view::npos &&
        stripped.find(';', colon + 1) != std::string_view::npos &&
        stripped.find('}', colon + 1) != std::string_view::npos) {
      return findLanguage("css");
    }
  }

  if (stripped.starts_with('<') &&
      (text.find("</") != std::string_view::npos || text.find("/>") != std::string_view::npos)) {
    return findLanguage(stripped.starts_with("<?xml") ? "xml" : "html");
  }

  return nullptr;
}

bool callOrAssignment(std::string_view text) noexcept {
  while (!text.empty()) {
    const auto newline = text.find('\n');
    const auto line = trim(text.substr(0, newline));
    std::size_t name{};

    while (name < line.size() && (identifier(line[name]) || line[name] == '.')) {
      ++name;
    }

    if (name != 0 && name < line.size()) {
      const auto suffix = trim(line.substr(name));

      if (suffix.starts_with('(') || (suffix.starts_with('=') && !suffix.starts_with("=="))) {
        return true;
      }
    }

    if (newline == std::string_view::npos) {
      break;
    }

    text.remove_prefix(newline + 1);
  }

  return false;
}

bool zigBuiltin(std::string_view text) noexcept {
  const bool publicFunction = contains(text, "pub fn ");
  bool quoted{};
  char delimiter{};
  std::size_t blockDepth{};

  for (std::size_t index = 0; index < text.size(); ++index) {
    const char ch = text[index];

    const auto suffix = text.substr(index);

    if (blockDepth != 0) {
      if (suffix.starts_with("/*")) {
        ++blockDepth;
        ++index;
      } else if (suffix.starts_with("*/")) {
        --blockDepth;
        ++index;
      }

      continue;
    }

    if (quoted) {
      if (ch == '\\') {
        index += index + 1 < text.size();
      } else if (ch == delimiter) {
        quoted = false;
      }

      continue;
    }

    if (suffix.starts_with("//")) {
      const auto newline = text.find('\n', index + 2);

      if (newline == std::string_view::npos) {
        return false;
      }

      index = newline;

      continue;
    }

    if (suffix.starts_with("/*")) {
      blockDepth = 1;
      ++index;

      continue;
    }

    if (ch == '\'' || ch == '"') {
      quoted = true;
      delimiter = ch;

      continue;
    }

    if (ch != '@' || index + 1 == text.size() || !identifier(text[index + 1])) {
      continue;
    }

    auto end = index + 1;

    while (end < text.size() && identifier(text[end])) {
      ++end;
    }

    const auto name = text.substr(index + 1, end - index - 1);
    auto arguments = end;

    while (arguments < text.size() && static_cast<unsigned char>(text[arguments]) <= ' ') {
      ++arguments;
    }

    if (arguments < text.size() && text[arguments] == '(' && (name == "import" || publicFunction)) {
      return true;
    }

    index = arguments - 1;
  }

  return false;
}

bool assemblySource(std::string_view text) noexcept {
  constexpr std::string_view INSTRUCTIONS[] = {"mov", "lea",  "add", "sub", "cmp",  "xor", "and",
                                               "or",  "test", "shl", "shr", "imul", "idiv"};
  constexpr std::string_view DECLARATIONS[] = {"equ",   "sbyte", "sword", "sdword", "sqword", "byte",  "word", "dword",
                                               "qword", "db",    "dw",    "dd",     "dq",     "real4", "real8"};

  while (!text.empty()) {
    const auto newline = text.find('\n');
    const auto rawLine = trim(text.substr(0, newline));
    const auto line = trim(rawLine.substr(0, rawLine.find(';')));
    const auto firstSpace = line.find_first_of(" \t");
    const auto first = line.substr(0, firstSpace);
    const auto rest = firstSpace == std::string_view::npos ? std::string_view{} : trim(line.substr(firstSpace));
    const auto matches = [](std::string_view token, const auto &names) {
      return std::ranges::any_of(names, [&](std::string_view name) {
        return equalName(token, name);
      });
    };

    if ((matches(first, INSTRUCTIONS) && rest.find(',') != std::string_view::npos) ||
        (equalName(first, "ret") && rest.empty()) ||
        ((equalName(first, ".data") || equalName(first, ".code") || equalName(first, ".const")) && rest.empty())) {
      return true;
    }

    const auto secondSpace = rest.find_first_of(" \t");

    if (!first.empty() &&
        first.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$") ==
          std::string_view::npos &&
        secondSpace != std::string_view::npos && matches(rest.substr(0, secondSpace), DECLARATIONS)) {
      const auto value = trim(rest.substr(secondSpace));

      if (!value.empty() &&
          (value.front() == '?' || value.front() == '\'' || value.front() == '"' || value.front() == '-' ||
           value.front() == '+' || (value.front() >= '0' && value.front() <= '9'))) {
        return true;
      }
    }

    if (newline == std::string_view::npos) {
      break;
    }

    text.remove_prefix(newline + 1);
  }

  return false;
}

// Detect SQL words outside quoted literals, so embedded queries do not select
// the SQL lexer for their containing language. The scan is bounded by the probe.
// Single quotes use SQL doubled-quote escaping; double quotes use host-style
// backslash escaping. This heuristic does not model every SQL dialect.
bool sqlEvidence(std::string_view text) noexcept {
  bool select{}, from{}, create{};
  bool leadingAllowed{true}, leadingSelect{};
  std::size_t position{};

  while (position < text.size()) {
    const char ch = text[position];

    if (text.substr(position, 2) == "--") {
      const auto end = text.find_first_of("\r\n", position + 2);

      position = end == std::string_view::npos ? text.size() : end;
      create = false;

      continue;
    }

    if (text.substr(position, 2) == "/*") {
      const auto end = text.find("*/", position + 2);

      position = end == std::string_view::npos ? text.size() : end + 2;
      create = false;

      continue;
    }

    if (ch == '"' || ch == '\'') {
      leadingAllowed = false;

      const bool triple = ch == '"' && text.substr(position, 3) == "\"\"\"";

      position += triple ? 3 : 1;

      while (position < text.size()) {
        if (ch == '"' && text[position] == '\\' && position + 1 < text.size()) {
          position += 2;
        } else if (triple && text.substr(position, 3) == "\"\"\"") {
          position += 3;

          break;
        } else if (!triple && text[position] == ch) {
          ++position;

          if (position < text.size() && text[position] == ch) {
            ++position;
          } else {
            break;
          }
        } else {
          ++position;
        }
      }

      create = false;

      continue;
    }

    if (!identifier(ch)) {
      if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
        create = false;
        leadingAllowed = false;
      }

      ++position;

      continue;
    }

    const auto start = position;

    while (position < text.size() && identifier(text[position])) {
      ++position;
    }

    const auto token = text.substr(start, position - start);

    if (leadingAllowed) {
      leadingSelect = word(token, "select");
      leadingAllowed = false;
    }

    if (word(token, "select")) {
      select = true;
    } else if (word(token, "from")) {
      from = true;
    }

    if (create && word(token, "table")) {
      return true;
    }

    create = word(token, "create");
  }

  // Preserve the prior detector for an explicit leading SELECT when dialect
  // quoting hides FROM from the conservative scan.
  return (select && from) || (leadingSelect && word(text, "from"));
}

const LanguageRecord *distinctiveLanguage(std::string_view text) noexcept {
  if (contains(text, "with ada.")) {
    return findLanguage("ada");
  }

  if (contains(text, "identification division")) {
    return findLanguage("cobol");
  }

  if (contains(text, "implicit none") || contains(text, "end program")) {
    return findLanguage("fortran");
  }

  if ((word(text, "program") && word(text, "begin")) || contains(text, "writeln(")) {
    return findLanguage("pascal");
  }

  if (contains(text, "use strict;") || contains(text, "my $")) {
    return findLanguage("perl");
  }

  if (contains(text, "printfn ") || contains(text, "[<entrypoint>]")) {
    return findLanguage("fsharp");
  }

  if (zigBuiltin(text)) {
    return findLanguage("zig");
  }

  if (contains(text, "-module(") || contains(text, "-export([")) {
    return findLanguage("erlang");
  }

  if (contains(text, "@interface ") || contains(text, "@implementation ")) {
    return findLanguage("objective-c");
  }

  if (contains(text, "sub main(") || contains(text, "end sub")) {
    return findLanguage("visualbasic");
  }

  if (contains(text, "library(") || (contains(text, "<-") && contains(text, "data.frame("))) {
    return findLanguage("r");
  }

  if (word(text, "function") && word(text, "end") && contains(text, "println(")) {
    return findLanguage("julia");
  }

  if (text.find('{') != std::string_view::npos &&
      (contains(text, "color:") || contains(text, "font-size:") || contains(text, "display:"))) {
    return findLanguage("css");
  }

  if (contains(text, "pragma solidity") || (word(text, "contract") && word(text, "address"))) {
    return findLanguage("solidity");
  }

  if (contains(text, "<?php")) {
    return findLanguage("php");
  }

  if (contains(text, "defmodule ") || contains(text, "defprotocol ")) {
    return findLanguage("elixir");
  }

  if (contains(text, "(defn ") || contains(text, "(ns ")) {
    return findLanguage("clojure");
  }

  if (contains(text, "fun main(") || contains(text, "data class ") || (word(text, "fun") && word(text, "val"))) {
    return findLanguage("kotlin");
  }

  if (contains(text, "import foundation") || contains(text, "guard let ") ||
      (word(text, "func") && contains(text, "->") && word(text, "string"))) {
    return findLanguage("swift");
  }

  if (contains(text, "extends app") || (word(text, "object") && word(text, "def")) ||
      (contains(text, "given ") && contains(text, "using "))) {
    return findLanguage("scala");
  }

  if (contains(text, "@grab(")) {
    return findLanguage("groovy");
  }

  if (contains(text, "{#if") || contains(text, "<svelte:")) {
    return findLanguage("svelte");
  }

  if (contains(text, "<template") && contains(text, "<script")) {
    return findLanguage("vue");
  }

  if (word(text, "from") && (word(text, "workdir") || word(text, "entrypoint") || word(text, "run")) &&
      !word(text, "import")) {
    return findLanguage("dockerfile");
  }

  if (contains(text, "#lang racket") || contains(text, "(define ") || contains(text, "(controller") ||
      contains(text, "(lambda ")) {
    return findLanguage("scheme");
  }

  if (contains(text, "(defun ") || contains(text, "(defmacro ")) {
    return findLanguage("lisp");
  }

  if (contains(text, "console.writeline") || contains(text, "using system") ||
      contains(text, "static void main(string")) {
    return findLanguage("csharp");
  }

  if (contains(text, "system.out.") || contains(text, "import java.") || contains(text, "implements runnable")) {
    return findLanguage("java");
  }

  if (contains(text, "#include <stdio.h>") || contains(text, "#include <stdlib.h>")) {
    return findLanguage("c");
  }

  if (contains(text, "let mut ") || contains(text, "use std::") ||
      (word(text, "fn") && (text.find("->") != std::string_view::npos || word(text, "impl")))) {
    return findLanguage("rust");
  }

  if (contains(text, "std::") || word(text, "constexpr") || word(text, "co_await") ||
      contains(text, "#include <iostream>")) {
    return findLanguage("cpp");
  }

  if ((contains(text, "interface ") || contains(text, "type ")) &&
      (text.find(": string") != std::string_view::npos || text.find(": number") != std::string_view::npos)) {
    return findLanguage("typescript");
  }

  if (contains(text, "console.log(") || contains(text, "document.queryselector") ||
      (contains(text, "=>") && (word(text, "const") || word(text, "let")))) {
    return findLanguage("javascript");
  }

  if (contains(text, "#!/usr/bin/env python") || contains(text, "#!/usr/bin/python") ||
      (word(text, "def") && text.find("):") != std::string_view::npos) ||
      (contains(text, "from ") && contains(text, " import "))) {
    return findLanguage("python");
  }

  if ((word(text, "func") && word(text, "package")) || contains(text, "fmt.println")) {
    return findLanguage("go");
  }

  if ((word(text, "puts") && (word(text, "def") || word(text, "require"))) || contains(text, "require_relative")) {
    return findLanguage("ruby");
  }

  if (contains(text, "write-host") || contains(text, "get-childitem") || contains(text, "[cmdletbinding")) {
    return findLanguage("powershell");
  }

  if (contains(text, "#!/bin/bash") || contains(text, "#!/bin/sh") || contains(text, "#!/usr/bin/env bash")) {
    return findLanguage("bash");
  }

  if (contains(text, "$ git ") || contains(text, "$ npm ") || contains(text, "ps c:\\")) {
    return findLanguage("console");
  }

  if (word(text, "local") && word(text, "function") && word(text, "end")) {
    return findLanguage("lua");
  }

  if (sqlEvidence(text)) {
    return findLanguage("sql");
  }

  if (contains(text, "<?xml")) {
    return findLanguage("xml");
  }

  if (contains(text, "<!doctype html") || contains(text, "<html") || contains(text, "<div ") ||
      contains(text, "</div>")) {
    return findLanguage("html");
  }

  if (contains(text, "let rec ") || contains(text, "let open ") ||
      (contains(text, "match ") && contains(text, " with"))) {
    return findLanguage("ocaml");
  }

  if (word(text, "datatype") && word(text, "fun")) {
    return findLanguage("sml");
  }

  if (contains(text, "::") && (word(text, "where") || contains(text, "putstrln"))) {
    return findLanguage("haskell");
  }

  if (contains(text, "\\documentclass") || contains(text, "\\begin{document}")) {
    return findLanguage("latex");
  }

  if (contains(text, "cmake_minimum_required(") || contains(text, "add_executable(")) {
    return findLanguage("cmake");
  }

  const auto stripped = trim(text);

  if ((stripped.starts_with('{') || stripped.starts_with('[')) && (contains(text, "\":") || contains(text, "\" :"))) {
    return findLanguage("json");
  }

  return nullptr;
}

struct KeywordLanguage {
  const LanguageRecord *language;
  std::unordered_set<std::string> words;
};

struct KeywordIndex {
  std::vector<KeywordLanguage> languages;
  std::unordered_map<std::string, std::size_t> frequency;

  KeywordIndex() {
    for (const auto &record : LANGUAGE_RECORDS) {
      if (record.name.ends_with("-like") || record.name == "plain" || record.name == "markup") {
        continue;
      }

      KeywordLanguage item{&record, {}};
      const std::string_view words = record.keywords[0];
      std::size_t start{};

      while (start < words.size()) {
        while (start < words.size() && !identifier(words[start])) {
          ++start;
        }

        auto end = start;

        while (end < words.size() && identifier(words[end])) {
          ++end;
        }

        if (end - start >= 2 && end - start <= 40) {
          std::string value(words.substr(start, end - start));

          std::ranges::transform(value, value.begin(), lower);
          item.words.insert(std::move(value));
        }

        start = end == start ? start + 1 : end;
      }

      for (const auto &value : item.words) {
        ++frequency[value];
      }

      languages.push_back(std::move(item));
    }
  }
};

Selection keywordLanguage(std::string_view text) {
  static const KeywordIndex INDEX;
  std::unordered_set<std::string> words;
  std::size_t start{};

  while (start < text.size()) {
    if (!identifier(text[start])) {
      ++start;

      continue;
    }

    auto end = start;

    while (end < text.size() && identifier(text[end])) {
      ++end;
    }

    if (end - start >= 2 && end - start <= 40) {
      std::string value(text.substr(start, end - start));

      std::ranges::transform(value, value.begin(), lower);
      words.insert(std::move(value));
    }

    start = end;
  }

  int best{}, second{};
  std::size_t matches{};
  const LanguageRecord *selected{};

  for (const auto &item : INDEX.languages) {
    int score{};
    std::size_t count{};

    for (const auto &value : words) {
      if (!item.words.contains(value)) {
        continue;
      }

      const auto frequency = INDEX.frequency.at(value);

      score += frequency == 1 ? 8 : frequency <= 3 ? 5 : frequency <= 10 ? 2 : 1;
      ++count;
    }

    if (score > best) {
      second = best;
      best = score;
      matches = count;
      selected = item.language;
    } else {
      second = std::max(second, score);
    }
  }

  constexpr int MIN_KEYWORD_SCORE = 14;
  constexpr int MIN_KEYWORD_MARGIN = 5;
  constexpr std::size_t MIN_KEYWORD_MATCHES = 3;

  if (best >= MIN_KEYWORD_SCORE && best - second >= MIN_KEYWORD_MARGIN && matches >= MIN_KEYWORD_MATCHES) {
    return {selected, CodeLanguageSource::CONTENT, true};
  }

  return {};
}
} // namespace

const LanguageRecord *findLanguage(std::string_view name) noexcept {
  name = trim(name);

  if (name.starts_with("language-")) {
    name.remove_prefix(9);
  } else if (name.starts_with("lang-")) {
    name.remove_prefix(5);
  }

  for (const auto &record : LANGUAGE_RECORDS) {
    if (equalName(name, record.name)) {
      return &record;
    }
  }

  for (const auto &alias : LANGUAGE_ALIASES) {
    if (equalName(name, alias.name)) {
      for (const auto &record : LANGUAGE_RECORDS) {
        if (record.name == alias.canonical) {
          return &record;
        }
      }
    }
  }

  return nullptr;
}

bool isCodeCaption(std::string_view text) noexcept {
  const auto *language = captionLanguage(text);

  if (!language) {
    return false;
  }

  text = trim(text);
  constexpr std::string_view MARKERS[] = {"language:", "code in ", "example in ", "examples in "};

  for (const auto marker : MARKERS) {
    if (startsFold(text, marker)) {
      return true;
    }
  }

  if (text.ends_with(':')) {
    text.remove_suffix(1);
    text = trim(text);
  }

  // A plain paragraph is weaker evidence than an actual heading or an explicit
  // language label. Single-letter variables and words such as Console/null
  // must not become persistent language context for later source regions.
  return language->name.size() >= 3 && language->name != "plain" && !ambiguousHeadingWord(text) &&
         !ambiguousHeadingWord(language->name);
}

const LanguageRecord *bookLanguage(std::string_view title) noexcept {
  const LanguageRecord *selected{};
  bool ambiguous{};

  const auto consider = [&](const LanguageRecord *language) {
    if (language && selected && selected != language) {
      ambiguous = true;
    } else if (language) {
      selected = language;
    }
  };

  for (const auto &language : LANGUAGE_RECORDS) {
    if (language.name.size() >= 3 && !language.name.ends_with("-like") && language.name != "plain" &&
        !ambiguousHeadingWord(language.name) && word(title, language.name)) {
      consider(&language);
    }
  }

  for (const auto &alias : LANGUAGE_ALIASES) {
    if ((alias.name.size() >= 3 || alias.name == "c#" || alias.name == "f#") && !ambiguousHeadingWord(alias.name) &&
        word(title, alias.name)) {
      consider(findLanguage(alias.canonical));
    }
  }

  if (contains(title, "c language") || contains(title, "c programming") || contains(title, "programming in c ")) {
    consider(findLanguage("c"));
  }

  if (contains(title, "programming in d") || contains(title, "d programming") || contains(title, "d language")) {
    consider(findLanguage("d"));
  }

  if (contains(title, "go language") || contains(title, "go programming") || contains(title, "programming in go")) {
    consider(findLanguage("go"));
  }

  return ambiguous ? nullptr : selected;
}

Selection detectLanguage(std::string_view text, std::string_view heading, bool candidate,
                         const LanguageRecord *bookContext) {
  if (const auto format = formatLanguage(text)) {
    return {format, CodeLanguageSource::CONTENT, true};
  }

  const auto shapedLines = codeLines(text);
  const auto distinctive = distinctiveLanguage(text);

  const bool singleDeclaration =
    shapedLines == 1 &&
    (text.find("->") != std::string_view::npos || text.find("=>") != std::string_view::npos ||
     (text.find('{') != std::string_view::npos && text.find('}') != std::string_view::npos) ||
     ((word(text, "int") || word(text, "const") || word(text, "return")) && text.find(';') != std::string_view::npos));
  bool punctuationEvidence = text.find_first_of("(){}[]=;#$") != std::string_view::npos ||
                             text.find("->") != std::string_view::npos || text.find("=>") != std::string_view::npos;
  const bool strong =
    ((shapedLines >= 2 || (distinctive && shapedLines >= 1)) && punctuationEvidence) || singleDeclaration;

  const bool contextualCode = bookContext && ((punctuationEvidence && (shapedLines != 0 || callOrAssignment(text))) ||
                                              (bookContext->name == "asm" && assemblySource(text)));

  if (candidate && !strong && !contextualCode) {
    return {};
  }

  if (const auto fromHeading = headingLanguage(heading)) {
    return {fromHeading, CodeLanguageSource::HEADING, strong};
  }

  if (distinctive) {
    return {distinctive, CodeLanguageSource::CONTENT, strong};
  }

  if (parenthesizedCode(text)) {
    return {findLanguage("lisp-like"), CodeLanguageSource::FAMILY, true};
  }

  if (bookContext && (strong || contextualCode)) {
    return {bookContext, CodeLanguageSource::BOOK_TITLE, true};
  }

  if (auto keywords = keywordLanguage(text); keywords.language) {
    return keywords;
  }

  if ((contains(text, "let ") || contains(text, "fun ") || contains(text, "val ")) &&
      (contains(text, "->") || contains(text, "=>"))) {
    return {findLanguage("ml-like"), CodeLanguageSource::FAMILY, strong};
  }

  if (text.find('(') != std::string_view::npos && (contains(text, "\n(") || trim(text).starts_with('('))) {
    return {findLanguage("lisp-like"), CodeLanguageSource::FAMILY, strong};
  }

  if (text.find('{') != std::string_view::npos || std::count(text.begin(), text.end(), ';') >= 2) {
    return {findLanguage("c-like"), CodeLanguageSource::FAMILY, strong};
  }

  if (contains(text, "$ ") || (word(text, "export") && text.find('=') != std::string_view::npos)) {
    return {findLanguage("shell-like"), CodeLanguageSource::FAMILY, strong};
  }

  if (contains(text, "</") || contains(text, "/>")) {
    return {findLanguage("markup"), CodeLanguageSource::FAMILY, strong};
  }

  return {findLanguage("plain"), CodeLanguageSource::FAMILY, strong};
}

CodeToken semanticToken(std::string_view tags, std::string_view name) noexcept {
  const auto has = [&](std::string_view key) {
    return word(tags, key) || contains(name, key);
  };

  if (has("comment"))
    return CodeToken::COMMENT;
  if (has("error"))
    return CodeToken::ERROR;
  if (has("preprocessor") || has("directive"))
    return CodeToken::PREPROCESSOR;
  if (has("string") || has("character") || has("regex"))
    return CodeToken::STRING;
  if (has("number") || has("numeric") || has("integer") || has("float"))
    return CodeToken::NUMBER;
  if (has("type") || has("class"))
    return CodeToken::TYPE;
  if (has("keyword") || has("reserved") || contains(name, "word"))
    return CodeToken::KEYWORD;
  if (has("function") || has("method"))
    return CodeToken::FUNCTION;
  if (has("tag"))
    return CodeToken::TAG;
  if (has("attribute"))
    return CodeToken::ATTRIBUTE;
  if (has("operator"))
    return CodeToken::OPERATOR;
  if (has("punctuation"))
    return CodeToken::PUNCTUATION;
  if (has("variable"))
    return CodeToken::VARIABLE;

  return CodeToken::TEXT;
}
} // namespace reader::syntax

namespace reader {
std::span<const CodeLanguage> codeLanguages() noexcept {
  return syntax::LANGUAGE_CATALOGUE;
}

std::string_view canonicalCodeLanguage(std::string_view name) noexcept {
  const auto *language = syntax::findLanguage(name);

  return language ? language->name : std::string_view{};
}

CodeToken authoredCodeToken(std::string_view classes) noexcept {
  while (!classes.empty()) {
    classes = syntax::trim(classes);

    const auto space = classes.find_first_of(" \t\n\r");
    auto name = classes.substr(0, space);

    if (name.starts_with("hljs-")) {
      name.remove_prefix(5);
    }

    const auto separator = name.find('_');

    if (separator != std::string_view::npos && syntax::findLanguage(name.substr(0, separator))) {
      name.remove_prefix(separator + 1);
    }

    if (name == "c" || name == "c1" || name == "c2" || name == "ch" || name == "cm" || name == "cs" ||
        name == "comment")
      return CodeToken::COMMENT;
    if (name == "cp" || name == "cpf" || name == "preprocessor" || name == "meta")
      return CodeToken::PREPROCESSOR;
    if (name == "k" || name == "kd" || name == "kn" || name == "kp" || name == "kr" || name == "kc" ||
        name == "keyword" || name == "literal")
      return CodeToken::KEYWORD;
    if (name == "kt" || name == "nc" || name == "nb" || name == "type" || name == "built_in" || name == "class-name" ||
        name == "class_")
      return CodeToken::TYPE;
    if (name == "nf" || name == "fm" || name == "function" || name == "title.function_" || name == "function_")
      return CodeToken::FUNCTION;
    if (name == "nv" || name == "vc" || name == "vg" || name == "vi" || name == "variable")
      return CodeToken::VARIABLE;
    if (name == "s" || name == "s1" || name == "s2" || name == "sa" || name == "sb" || name == "sc" || name == "sd" ||
        name == "se" || name == "sh" || name == "si" || name == "sr" || name == "ss" || name == "sx" ||
        name == "string" || name == "char" || name == "regexp")
      return CodeToken::STRING;
    if (name == "m" || name == "mb" || name == "mf" || name == "mh" || name == "mi" || name == "mo" || name == "il" ||
        name == "number")
      return CodeToken::NUMBER;
    if (name == "o" || name == "ow" || name == "operator")
      return CodeToken::OPERATOR;
    if (name == "p" || name == "punctuation")
      return CodeToken::PUNCTUATION;
    if (name == "nt" || name == "tag")
      return CodeToken::TAG;
    if (name == "na" || name == "nd" || name == "attr" || name == "attribute")
      return CodeToken::ATTRIBUTE;
    if (name == "gp" || name == "prompt")
      return CodeToken::PROMPT;
    if (name == "go" || name == "output")
      return CodeToken::OUTPUT;
    if (name == "err" || name == "error")
      return CodeToken::ERROR;

    if (space == std::string_view::npos) {
      break;
    }

    classes.remove_prefix(space + 1);
  }

  return CodeToken::NONE;
}
} // namespace reader
