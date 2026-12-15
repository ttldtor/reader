// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/source_text.hpp"
#include "plain_text.hpp"
#include "reader/syntax.hpp"

#include <array>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

namespace reader {
namespace {
struct NameMapping {
  std::string_view name;
  std::string_view language;
};

constexpr NameMapping SOURCE_FILENAMES[]{
  {"cmakelists.txt", "cmake"},  {"makefile", "makefile"},        {"gnumakefile", "makefile"},
  {"dockerfile", "dockerfile"}, {"containerfile", "dockerfile"}, {".bashrc", "bash"},
  {".bash_profile", "bash"},    {".bash_aliases", "bash"},       {".profile", "bash"},
  {".editorconfig", "ini"},
};

constexpr NameMapping SOURCE_EXTENSIONS[]{
  {".c", "c"},
  {".h", "cpp"},
  {".cpp", "cpp"},
  {".cc", "cpp"},
  {".cxx", "cpp"},
  {".c++", "cpp"},
  {".hpp", "cpp"},
  {".hh", "cpp"},
  {".hxx", "cpp"},
  {".h++", "cpp"},
  {".ipp", "cpp"},
  {".tpp", "cpp"},
  {".inl", "cpp"},
  {".py", "python"},
  {".pyw", "python"},
  {".pyi", "python"},
  {".js", "javascript"},
  {".mjs", "javascript"},
  {".cjs", "javascript"},
  {".jsx", "javascript"},
  {".ts", "typescript"},
  {".mts", "typescript"},
  {".cts", "typescript"},
  {".tsx", "typescript"},
  {".vue", "vue"},
  {".svelte", "svelte"},
  {".rs", "rust"},
  {".go", "go"},
  {".java", "java"},
  {".cs", "csharp"},
  {".d", "d"},
  {".di", "d"},
  {".fs", "fsharp"},
  {".fsi", "fsharp"},
  {".fsx", "fsharp"},
  {".kt", "kotlin"},
  {".kts", "kotlin"},
  {".swift", "swift"},
  {".scala", "scala"},
  {".rb", "ruby"},
  {".php", "php"},
  {".lua", "lua"},
  {".pl", "perl"},
  {".pm", "perl"},
  {".r", "r"},
  {".dart", "dart"},
  {".zig", "zig"},
  {".nim", "nim"},
  {".hs", "haskell"},
  {".lhs", "literatehaskell"},
  {".ml", "ocaml"},
  {".mli", "ocaml"},
  {".clj", "clojure"},
  {".cljs", "clojure"},
  {".ex", "elixir"},
  {".exs", "elixir"},
  {".erl", "erlang"},
  {".hrl", "erlang"},
  {".jl", "julia"},
  {".css", "css"},
  {".sql", "sql"},
  {".json", "json"},
  {".yaml", "yaml"},
  {".yml", "yaml"},
  {".xml", "xml"},
  {".xsd", "xml"},
  {".xsl", "xml"},
  {".xslt", "xml"},
  {".svg", "xml"},
  {".ini", "ini"},
  {".cfg", "ini"},
  {".conf", "conf"},
  {".properties", "props"},
  {".toml", "toml"},
  {".cmake", "cmake"},
  {".mk", "makefile"},
  {".make", "makefile"},
  {".sh", "bash"},
  {".bash", "bash"},
  {".bat", "batch"},
  {".cmd", "batch"},
  {".ps1", "powershell"},
  {".psm1", "powershell"},
  {".psd1", "powershell"},
  {".diff", "diff"},
  {".patch", "diff"},
  {".mm", "objective-c"},
  {".sml", "sml"},
  {".scm", "scheme"},
  {".smd", "scheme"},
  {".ss", "scheme"},
  {".lisp", "lisp"},
  {".lsp", "lisp"},
  {".wxm", "maxima"},
  {".btm", "tcmd"},
  {".nix", "nix"},
  {".f", "fortran"},
  {".for", "fortran"},
  {".f90", "fortran"},
  {".f95", "fortran"},
  {".f2k", "fortran"},
  {".f03", "fortran"},
  {".f08", "fortran"},
  {".pas", "pascal"},
  {".dpr", "pascal"},
  {".dpk", "pascal"},
  {".adb", "ada"},
  {".ads", "ada"},
  {".ada", "ada"},
  {".cob", "cobol"},
  {".cbl", "cobol"},
  {".cpy", "cobol"},
  {".copy", "cobol"},
  {".mod", "modula"},
  {".m3", "modula"},
  {".mg", "modula"},
  {".i3", "modula"},
  {".ig", "modula"},
  // Keep the established .fs/F# and .r/R choices; these alternatives are explicit.
  {".forth", "forth"},
  {".reb", "rebol"},
  {".ps", "postscript"},
  {".eps", "postscript"},
  {".mp", "metapost"},
  {".mpx", "metapost"},
  {".asy", "asy"},
  {".pov", "pov"},
  {".csd", "csound"},
  {".orc", "csound"},
  {".sco", "csound"},
  {".vhd", "vhdl"},
  {".vhdl", "vhdl"},
  {".v", "verilog"},
  {".vh", "verilog"},
  {".sv", "verilog"},
  {".svh", "verilog"},
  {".gd", "gdscript"},
  {".groovy", "groovy"},
  {".coffee", "coffeescript"},
  {".raku", "raku"},
  {".rakumod", "raku"},
  {".p6", "raku"},
  {".pm6", "raku"},
  {".tcl", "tcl"},
  {".vbs", "vbscript"},
  {".vb", "visualbasic"},
  {".plm", "pl/m"},
  {".prg", "flagship"},
  {".osx", "oscript"},
  {".magik", "magiksf"},
  {".kix", "kix"},
  {".kvs", "kvirc"},
  {".iss", "inno"},
  {".nsi", "nsis"},
  {".nsh", "nsis"},
  {".gui", "gui4cli"},
  {".ecl", "ecl"},
  {".g", "gap"},
  {".gi", "gap"},
  {".bb", "blitzbasic"},
  {".clw", "clarion"},
  {".vw", "dataflex"},
  {".bc", "baan"},
  {".tal", "tal"},
  {".tacl", "tacl"},
  {".do", "stata"},
  {".sas", "sas"},
  {".au3", "au3"},
  {".il", "cil"},
  {".s", "asm"},
  {".asm", "asm"},
  // Several supported languages share each suffix. Recognize source content,
  // preserve a filename-derived plain hint and let an explicit override select a lexer.
  {".m", "plain"},
  {".e", "plain"},
  {".st", "plain"},
  {".sol", "plain"},
  {".mac", "plain"},
  {".pb", "plain"},
  {".bas", "plain"},
  {".pro", "plain"},
  {".t", "plain"},
  {".p", "plain"},
};

constexpr auto SOURCE_SUFFIXES = [] {
  std::array<std::string_view, std::size(SOURCE_EXTENSIONS)> suffixes{};
  std::size_t index{};
  for (const auto &mapping : SOURCE_EXTENSIONS) {
    suffixes[index++] = mapping.name;
  }
  return suffixes;
}();

char lowerAscii(char value) noexcept {
  return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
}

std::string lowerAscii(std::string_view text) {
  std::string result;
  result.reserve(text.size());

  for (const auto ch : text) {
    result.push_back(lowerAscii(ch));
  }

  return result;
}

std::string_view lookup(std::span<const NameMapping> table, std::string_view key) noexcept {
  for (const auto &entry : table) {
    if (entry.name == key) {
      return entry.language;
    }
  }

  return {};
}
} // namespace

std::span<const std::string_view> sourceFileSuffixes() noexcept {
  return SOURCE_SUFFIXES;
}

std::string_view sourceLanguageForPath(const std::filesystem::path &path) {
  const auto raw = path.filename().u8string();
  std::string filename;
  filename.reserve(raw.size());

  for (const auto ch : raw) {
    filename.push_back(static_cast<char>(ch));
  }

  filename = lowerAscii(filename);

  if (const auto named = lookup(SOURCE_FILENAMES, filename); !named.empty()) {
    return named;
  }

  const auto dot = filename.find_last_of('.');

  if (dot == std::string::npos || dot == 0) {
    return {};
  }

  const auto extension = std::string_view(filename).substr(dot);
  const auto language = lookup(SOURCE_EXTENSIONS, extension);

  return canonicalCodeLanguage(language);
}

Document loadSourceText(std::span<const std::uint8_t> bytes, const LoadOptions &options, const Limits &limits,
                        std::string_view languageHint) {
  if (options.textMode != TextMode::AUTO && options.textMode != TextMode::REFLOW &&
      options.textMode != TextMode::LITERAL) {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid text mode");
  }

  std::string canonical;

  if (!languageHint.empty()) {
    const auto recognized = canonicalCodeLanguage(languageHint);

    if (recognized.empty()) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid source language hint");
    }

    canonical.assign(recognized);
  }

  LoadOptions literalOptions{options.textEncoding, TextMode::LITERAL, options.detection};
  auto document = formats::loadText(bytes, literalOptions, limits);

  document.format = BookFormat::SOURCE;
  document.textLayout = TextLayoutInfo{TextMode::LITERAL, false};

  for (auto &block : document.blocks) {
    auto *paragraph = std::get_if<Paragraph>(&block);

    if (!paragraph) {
      continue;
    }

    paragraph->preformatted = true;
    paragraph->codeGroup = 1;
    paragraph->codeCandidate = false;

    if (!canonical.empty()) {
      paragraph->codeLanguage = canonical;
      paragraph->codeLanguageHintSource = CodeLanguageSource::FILENAME;
    }
  }

  return document;
}
} // namespace reader
