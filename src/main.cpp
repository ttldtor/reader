// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/app.hpp"
#include "reader/comic.hpp"
#include "reader/paged_book.hpp"

#include <charconv>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifdef _WIN32
#  define NOMINMAX
#  include <windows.h>
#endif

namespace {
constexpr int USAGE_ERROR = 2;
constexpr int DOCUMENT_ERROR = 3;
constexpr int RUNTIME_ERROR = 4;
constexpr int MIN_COLUMNS = 10;
constexpr int MAX_COLUMNS = 200;
constexpr int MAX_CELL_SIZE = 256;

#ifdef _WIN32
using NativeChar = wchar_t;
using NativeString = std::wstring;
#else
using NativeChar = char;
using NativeString = std::string;
#endif

std::string utf8(const NativeString &value) {
#ifdef _WIN32
  if (value.empty())
    return {};
  int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr,
                                 0, nullptr, nullptr);
  if (!size)
    throw std::invalid_argument("Argument contains invalid Unicode");
  std::string result(static_cast<std::size_t>(size), '\0');
  if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(),
                           size, nullptr, nullptr)) {
    throw std::invalid_argument("Argument contains invalid Unicode");
  }

  return result;
#else
  return value;
#endif
}

void printHelp() {
  std::cout
    << "Reader - read local ebooks in a terminal\n"
       "Usage: reader [OPTIONS] BOOK\n"
       "       reader --inspect BOOK\n"
       "       reader --list-encodings\n"
       "       reader --library [--library-root DIR ...] [BOOK]\n"
       "       reader --help\n\n"
       "Options:\n"
       "  --help             Show this help without opening files or a terminal session.\n"
       "  --inspect          Print document and navigation counts without opening the UI.\n"
       "  --encoding NAME    TXT/Markdown/HTML: auto (detect), strict (BOM or UTF-8), or explicit codec.\n"
       "                     CSV/TSV tables: auto uses BOM or strict UTF-8; bounded Unicode/1251/1252 only.\n"
       "                     Shift+F4 switches table/literal text; the command is also in Menu.\n"
       "                     Tables open interactively with finite record/column windows; --inspect is unsupported.\n"
       "  --list-encodings   List supported codecs without opening files.\n"
       "  --text-mode MODE   TXT layout: auto, reflow or literal (default: auto).\n"
       "                     Literal preserves lines/indentation; invalid text is rejected.\n"
       "  --syntax MODE      auto, author or off (default: auto).\n"
       "  --code-language ID Fallback language/family when author metadata is absent.\n"
       "                     Default: infer from headings and code.\n"
       "  --list-code-languages  List supported identifiers without opening a book.\n"
       "  --cell-size WxH    Override terminal graphic cell size in pixels (1..256 each).\n"
       "                     Default: detect from terminal.\n"
       "  --columns N        Maximum reading width, 10..200 (default: saved value or 90).\n"
       "  --alignment NAME   left, center, right or justify (default: saved value or left).\n"
       "  --theme MODE       auto, light, paper, dark or midnight (default: saved value or auto).\n"
       "  --keymap PROFILE   standard, vim or emacs; bypass implicit keymap.xml.\n"
       "  --keymap-file FILE Read custom keymap XML instead; F11 reloads it.\n"
       "  --opds URL         Open an explicit public OPDS 1.2 catalogue; BOOK is optional.\n"
       "  --download-dir DIR Retain explicitly downloaded books in DIR; required with --no-state.\n"
       "  --library          Start in the library (F1 toggles); BOOK is optional.\n"
       "  --library-root DIR Add and index an explicit folder; repeat at most eight times.\n"
       "                     F12 cycles modes; explicit CLI mode applies to this session only.\n"
       "                     Auto uses terminal colors, or dark when they are unavailable.\n"
       "  --memory-mib N     Shared document/render budget, 64..4096 MiB (default: 512); not RSS.\n"
       "  --cache-mib N      Paged RGB resident budget, 16..1024 MiB (default: 128).\n"
       "  --page-mib N       Encoded comic page limit, 1..128 MiB (default: 32).\n"
       "  --comic-wheel-lines N  Paged wheel step in cell rows, 1..20 (default: 1).\n"
       "  --no-images        Hide illustrations (default: saved preference or enabled).\n"
       "  --state-dir DIR    Store positions, recent books and preferences in DIR (default: per-user).\n"
       "  --no-state         Disable state I/O and implicit keymap.xml loading.\n"
       "  --djvu-subsample N  DjVu source reduction: auto or 1-16 (default: auto).\n"
       "  --pdf-engine MODE  pdfium (default), prefer-native (fallback), native (strict subset).\n"
       "  --pdf-dpi N        PDF source raster DPI, 36-300 (default: 144).\n"
       "  --                 End options; allows a BOOK name beginning with '-'.\n\n"
       "BOOK is a local TXT/TEXT, Markdown, HTML/XHTML, DOC/DOCX/CHM, ODT, RTF, FB2, FB2.ZIP, EPUB, "
       "MOBI/AZW/AZW3, "
       "PDF, DjVu, CBZ/ZIP, CBR/RAR or CB7/7z file "
       "or image "
       "directory; DRM is "
       "unsupported.\n"
       "Inspection reads BOOK but does not use state or start the UI. Interactive reading\n"
       "may create the state directory and update positions/recent history when state is enabled;\n"
       "F12 also saves the global theme choice. --theme alone does not save that override.\n"
       "Keymap options are mutually exclusive. Default: state-dir/keymap.xml, else standard.\n"
       "Keymap files are read-only, limited to 64 KiB; invalid files fall back to Standard.\n"
       "F11 reloads the same source; F10 always quits. Editors retain ordinary text input.\n"
       "Exit codes: 0 success, 2 invalid arguments, 3 book/document error,\n"
       "            4 terminal, state or other runtime error. Output is UTF-8.\n";
}

int parseInteger(std::string_view text, int low, int high) {
  int value{};

  auto result = std::from_chars(text.data(), text.data() + text.size(), value);

  if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size() || value < low ||
      value > high) {
    throw std::invalid_argument("Invalid numeric option value");
  }

  return value;
}

reader::PixelSize parseCell(std::string_view text) {
  auto separator = text.find('x');

  if (separator == std::string_view::npos || text.find('x', separator + 1) != std::string_view::npos) {
    throw std::invalid_argument("Cell size must be WxH");
  }

  return {parseInteger(text.substr(0, separator), 1, MAX_CELL_SIZE),
          parseInteger(text.substr(separator + 1), 1, MAX_CELL_SIZE)};
}

reader::Alignment parseAlignment(std::string_view text) {
  if (text == "left")
    return reader::Alignment::LEFT;
  if (text == "center")
    return reader::Alignment::CENTER;
  if (text == "right")
    return reader::Alignment::RIGHT;
  if (text == "justify")
    return reader::Alignment::JUSTIFY;
  throw std::invalid_argument("Invalid alignment");
}

reader::SyntaxMode parseSyntax(std::string_view value) {
  if (value == "auto")
    return reader::SyntaxMode::AUTO;
  if (value == "author")
    return reader::SyntaxMode::AUTHOR;
  if (value == "off")
    return reader::SyntaxMode::OFF;

  throw std::invalid_argument("Syntax mode must be auto, author or off");
}

reader::TextMode parseTextMode(std::string_view value) {
  if (value == "auto") {
    return reader::TextMode::AUTO;
  }

  if (value == "reflow") {
    return reader::TextMode::REFLOW;
  }

  if (value == "literal") {
    return reader::TextMode::LITERAL;
  }

  throw std::invalid_argument("Text mode must be auto, reflow or literal");
}

void inspect(const reader::Document &document) {
  std::size_t paragraphs{}, images{}, links{}, tokens{};
  std::set<std::size_t> codeGroups;
  std::map<std::string, std::size_t> languages;
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      ++paragraphs;

      if (paragraph->codeGroup != 0 && !paragraph->syntaxLanguage.empty() &&
          codeGroups.insert(paragraph->codeGroup).second) {
        ++languages[paragraph->syntaxLanguage];
      }

      for (const auto &span : paragraph->spans) {
        if (!span.link.empty())
          ++links;
        if (span.token != reader::CodeToken::NONE)
          ++tokens;
      }
    } else {
      ++images;
    }
  }
  std::cout << "Format: " << reader::formatName(document.format) << '\n'
            << "Blocks: " << document.blocks.size() << '\n'
            << "Paragraphs: " << paragraphs << '\n'
            << "Images: " << images << '\n'
            << "Resources: " << document.resources.size() << '\n'
            << "Contents: " << document.contents.size() << '\n'
            << "Links: " << links << '\n'
            << "Anchors: " << document.anchors.size() << '\n'
            << "Code regions: " << codeGroups.size() << '\n'
            << "Code token runs: " << tokens << '\n';

  if (document.textDecoding) {
    const auto &info = *document.textDecoding;
    const auto origin = info.origin == reader::TextEncodingOrigin::DETECTED         ? "detected"
                        : info.origin == reader::TextEncodingOrigin::BOM            ? "BOM"
                        : info.origin == reader::TextEncodingOrigin::UTF8_VALIDATED ? "validated"
                                                                                    : "explicit";

    std::cout << "Text encoding: " << reader::textEncodingName(info.encoding) << " (" << origin << ")\n";
  }

  if (document.textLayout) {
    const auto &info = *document.textLayout;
    const auto mode = info.mode == reader::TextMode::LITERAL ? "literal" : "reflow";

    std::cout << "Text layout: " << mode << " (" << (info.automatic ? "auto" : "explicit") << ")\n";

  }

  for (const auto &[language, count] : languages) {
    std::cout << "Code language: " << language << " (" << count << ")\n";
  }
}

int run(int argc, NativeChar **argv) {
  for (int index = 1; index < argc; ++index) {
    if (utf8(argv[index]) == "--")
      break;
    if (utf8(argv[index]) == "--list-encodings") {
      std::cout << "auto\nstrict\n";
      for (const auto &encoding : reader::textEncodings())
        std::cout << encoding.name << '\n';

      return 0;
    }

    if (utf8(argv[index]) == "--list-code-languages") {
      for (const auto &language : reader::codeLanguages()) {
        std::cout << language.name << '\n';
      }

      return 0;
    }

    if (utf8(argv[index]) == "--help") {
      printHelp();

      return 0;
    }
  }

  reader::ReaderOptions options;
  bool inspectOnly = false;
  bool endOptions = false;
  bool haveBook = false;
  for (int index = 1; index < argc; ++index) {
    NativeString native = argv[index];

    auto arg = utf8(native);

    if (!endOptions && arg == "--") {
      endOptions = true;
    } else if (!endOptions && arg == "--inspect") {
      inspectOnly = true;
    } else if (!endOptions && arg == "--no-images") {
      options.images = false;
    } else if (!endOptions && arg == "--no-state") {
      options.state = false;
    } else if (!endOptions && arg == "--library") {
      options.library = true;
    } else if (!endOptions &&
               (arg == "--cell-size" || arg == "--columns" || arg == "--alignment" || arg == "--state-dir" ||
                arg == "--memory-mib" || arg == "--cache-mib" || arg == "--page-mib" || arg == "--syntax" ||
                arg == "--code-language" || arg == "--encoding" || arg == "--text-mode" || arg == "--theme" ||
                arg == "--keymap" || arg == "--keymap-file" || arg == "--comic-wheel-lines" || arg == "--pdf-dpi" ||
                arg == "--pdf-engine" ||
                arg == "--djvu-subsample" || arg == "--library-root" || arg == "--opds" || arg == "--download-dir")) {
      if (++index >= argc)
        throw std::invalid_argument("Option requires a value: " + arg);
      NativeString value = argv[index];
      if (value.empty())
        throw std::invalid_argument("Option value must not be empty: " + arg);
      if (arg == "--opds") {
        options.opds = utf8(value);
        options.library = true;
      } else if (arg == "--download-dir") {
        options.downloadDirectory = value;
      } else if (arg == "--library-root") {
        if (options.libraryRoots.size() >= 8) {
          throw std::invalid_argument("At most eight library folders may be queued");
        }

        options.libraryRoots.emplace_back(value);
        options.library = true;
      } else if (arg == "--keymap") {
        options.keymap = reader::parseKeymapProfile(utf8(value));

        if (!options.keymap) {
          throw std::invalid_argument("Keymap must be standard, vim or emacs");
        }
      } else if (arg == "--keymap-file") {
        options.keymapFile = std::filesystem::path(value);
      } else if (arg == "--encoding") {
        const auto encoding = reader::parseTextEncoding(utf8(value));

        if (!encoding)
          throw std::invalid_argument("Unknown encoding; use --list-encodings");

        options.load.textEncoding = *encoding;
      } else if (arg == "--text-mode") {
        options.load.textMode = parseTextMode(utf8(value));
      } else if (arg == "--theme") {
        options.theme = reader::parseThemeMode(utf8(value));

        if (!options.theme) {
          throw std::invalid_argument("Theme must be auto, light, paper, dark or midnight");
        }
      } else if (arg == "--syntax")
        options.syntax.mode = parseSyntax(utf8(value));
      else if (arg == "--code-language") {
        const auto name = reader::canonicalCodeLanguage(utf8(value));

        if (name.empty()) {
          throw std::invalid_argument("Unknown code language; use --list-code-languages");
        }

        options.syntax.language = name;
      } else if (arg == "--state-dir")
        options.stateDirectory = std::filesystem::path(value);
      else if (arg == "--cell-size")
        options.cell = parseCell(utf8(value));
      else if (arg == "--columns")
        options.columns = parseInteger(utf8(value), MIN_COLUMNS, MAX_COLUMNS);
      else if (arg == "--memory-mib")
        options.memoryMiB = static_cast<std::size_t>(parseInteger(utf8(value), 64, 4096));
      else if (arg == "--cache-mib")
        options.pageCacheMiB = static_cast<std::size_t>(parseInteger(utf8(value), 16, 1024));
      else if (arg == "--page-mib")
        options.pageMiB = static_cast<std::size_t>(parseInteger(utf8(value), 1, 128));
      else if (arg == "--djvu-subsample")
        options.djvu.subsample = utf8(value) == "auto"
                                   ? reader::AUTO_DJVU_SUBSAMPLE
                                   : parseInteger(utf8(value), reader::MIN_DJVU_SUBSAMPLE, reader::MAX_DJVU_SUBSAMPLE);
      else if (arg == "--pdf-dpi")
        options.pdf.dpi = parseInteger(utf8(value), reader::MIN_PDF_DPI, reader::MAX_PDF_DPI);
      else if (arg == "--pdf-engine") {
        const auto mode = utf8(value);
        if (mode == "pdfium")
          options.pdf.engine = reader::PdfEngine::PDFIUM;
        else if (mode == "prefer-native")
          options.pdf.engine = reader::PdfEngine::PREFER_NATIVE;
        else if (mode == "native")
          options.pdf.engine = reader::PdfEngine::NATIVE_ONLY;
        else
          throw std::invalid_argument("Invalid PDF engine");
      } else if (arg == "--comic-wheel-lines")
        options.comicWheelLines = parseInteger(utf8(value), 1, reader::MAX_COMIC_WHEEL_LINES);
      else
        options.alignment = parseAlignment(utf8(value));
    } else if (!endOptions && !arg.empty() && arg.front() == '-') {
      throw std::invalid_argument("Unknown option: " + arg);
    } else {
      if (haveBook || native.empty())
        throw std::invalid_argument("Exactly one BOOK is required");
      options.book = std::filesystem::path(native);
      haveBook = true;
    }
  }
  if (options.keymap && !options.keymapFile.empty()) {
    throw std::invalid_argument("Use either --keymap or --keymap-file");
  }

  if (!haveBook && (!options.library || inspectOnly))
    throw std::invalid_argument("BOOK is required");

  if (inspectOnly) {
    try {
      if (reader::isPagedPath(options.book)) {
        reader::ComicLimits limits;
        limits.maxPageBytes = options.pageMiB * 1024 * 1024;

        auto source = reader::openPagedBook(options.book, limits, options.pdf, options.djvu);
        std::cout << "Format: " << reader::formatName(source->format()) << '\n'
                  << "Pages: " << source->pages().size() << '\n';
        if (source->format() == reader::BookFormat::PDF || source->format() == reader::BookFormat::DJVU) {
          std::cout << "Title: " << source->title() << '\n' << "Contents: " << source->outline().size() << '\n';
        }

        if (source->format() == reader::BookFormat::PDF) {
          std::cout << "Raster DPI: " << options.pdf.dpi << '\n';
        } else if (source->format() == reader::BookFormat::DJVU) {
          std::cout << "Source subsample: "
                    << (options.djvu.subsample ? std::to_string(options.djvu.subsample) : "auto") << '\n';
        }
      } else {
        auto document = reader::loadBook(options.book, {}, options.load);

        reader::highlightCode(document, options.syntax);
        inspect(document);
      }

      return 0;
    } catch (const reader::ReaderError &error) {
      std::cerr << "Reader: " << error.what() << '\n';

      return DOCUMENT_ERROR;
    }
  }

  return reader::runReader(options);
}

int entry(int argc, NativeChar **argv) {
  try {
    return run(argc, argv);
  } catch (const std::invalid_argument &error) {
    std::cerr << "Reader: " << error.what() << "\nUse --help for usage.\n";

    return USAGE_ERROR;
  } catch (const reader::ReaderError &error) {
    std::cerr << "Reader: " << error.what() << '\n';

    return error.code == reader::ErrorCode::IO_ERROR ? RUNTIME_ERROR : DOCUMENT_ERROR;
  } catch (const std::exception &error) {
    std::cerr << "Reader: " << error.what() << '\n';

    return RUNTIME_ERROR;
  }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
  // Native document handlers do not need JIT code. Apply the policy before parsing any input.
  PROCESS_MITIGATION_DYNAMIC_CODE_POLICY policy{};

  policy.ProhibitDynamicCode = 1;
  SetProcessMitigationPolicy(ProcessDynamicCodePolicy, &policy, sizeof(policy));

  PROCESS_MITIGATION_DYNAMIC_CODE_POLICY active{};

  if (!GetProcessMitigationPolicy(GetCurrentProcess(), ProcessDynamicCodePolicy, &active, sizeof(active)) ||
      !active.ProhibitDynamicCode || active.AllowThreadOptOut || active.AllowRemoteDowngrade) {
    std::cerr << "Reader: Windows dynamic code protection is unavailable.\n";

    return RUNTIME_ERROR;
  }

  return entry(argc, argv);
}
#else
int main(int argc, char **argv) {
  return entry(argc, argv);
}
#endif
