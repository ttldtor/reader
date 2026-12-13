// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/book_metadata.hpp"
#include "reader/document.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <miniz.h>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace reader;
namespace fs = std::filesystem;
using Member = std::pair<std::string, std::string>;

static_assert(!std::is_nothrow_move_constructible_v<BookMetadata>);
static_assert(std::is_nothrow_move_assignable_v<BookMetadata>);

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

class Fixtures {
public:
  Fixtures()
      : root(fs::temp_directory_path() /
             ("reader-metadata-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
    check(fs::create_directory(root), "Cannot create metadata fixture directory");
  }

  ~Fixtures() {
    std::error_code ignored;

    if (root.parent_path() == fs::temp_directory_path() &&
        root.filename().string().starts_with("reader-metadata-tests-")) {
      fs::remove_all(root, ignored);
    }
  }

  fs::path write(const fs::path &name, std::string_view bytes) {
    const auto path = root / name;
    std::ofstream output(path, std::ios::binary);

    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    check(!output.fail(), "Cannot write metadata fixture");

    return path;
  }

  fs::path zip(const fs::path &name, const std::vector<Member> &members) {
    mz_zip_archive archive{};

    check(mz_zip_writer_init_heap(&archive, 0, 0), "Cannot initialize metadata ZIP fixture");

    void *bytes{};
    size_t count{};

    try {
      for (const auto &[part, content] : members) {
        check(mz_zip_writer_add_mem(&archive, part.c_str(), content.data(), content.size(), MZ_BEST_COMPRESSION),
              "Cannot add metadata ZIP part");
      }

      check(mz_zip_writer_finalize_heap_archive(&archive, &bytes, &count), "Cannot finalize metadata ZIP");
      mz_zip_writer_end(&archive);

      const auto path = write(name, std::string_view(static_cast<const char *>(bytes), count));

      mz_free(bytes);

      return path;
    } catch (...) {
      mz_zip_writer_end(&archive);
      mz_free(bytes);
      throw;
    }
  }

  fs::path root;
};

const std::string DESCRIPTION = "<f:description><f:title-info><f:genre>sf</f:genre>"
                                "<f:author><f:first-name>Иван</f:first-name><f:middle-name>Иванович</f:middle-name>"
                                "<f:last-name>Петров</f:last-name></f:author>"
                                "<f:author><f:nickname>Other</f:nickname></f:author>"
                                "<f:book-title>Название &amp; книга</f:book-title><f:lang>ru</f:lang>"
                                "<f:sequence name='Серия' number='02'/></f:title-info>"
                                "<f:document-info><f:id>document-id</f:id></f:document-info>"
                                "<f:publish-info><f:isbn>978-1-234-56789-0</f:isbn></f:publish-info></f:description>";

std::string fb2(std::string_view body = "body") {
  return "<?xml version='1.0' encoding='UTF-8'?><f:FictionBook xmlns:f='http://www.gribuser.ru/xml/fictionbook/2.0'>" +
         DESCRIPTION + "<f:body><f:p>" + std::string(body) + "</f:p></f:body></f:FictionBook>";
}

void checkFb2(const BookMetadata &metadata) {
  check(metadata.embedded && metadata.diagnostic.empty(), "FB2 embedded metadata missing");
  check(metadata.title == "Название & книга" && metadata.language == "ru", "FB2 title/language mismatch");
  check(metadata.authors == std::vector<std::string>{"Иван Иванович Петров", "Other"}, "FB2 author order mismatch");
  check(metadata.series == "Серия" && metadata.volume == "02", "FB2 series mismatch");
  check(metadata.identifiers.size() == 2 && metadata.identifiers[0].scheme == "ISBN" &&
          metadata.identifiers[0].value == "978-1-234-56789-0" && metadata.identifiers[1].scheme == "FB2",
        "FB2 identifiers mismatch");
}

void fb2Metadata(Fixtures &fixtures) {
  const auto path = fixtures.write(fs::path(u8"Книга.fb2"), fb2(std::string(8 * 1024 * 1024, 'b')));
  MetadataLimits limits;

  limits.maxReadBytes = 8192;
  limits.maxMetadataBytes = 4096;
  checkFb2(readBookMetadata(path, limits));
  check(isLibraryBookPath(path), "Unicode book path not admitted");

  const auto zipped =
    fixtures.zip(fs::path(u8"Книга.fb2.zip"), {{"text/book.fb2", fb2(std::string(8 * 1024 * 1024, 'b'))}});

  limits.maxReadBytes = 256 * 1024;
  checkFb2(readBookMetadata(zipped, limits));
  check(readBookMetadata(zipped, limits).format == "FB2.ZIP", "ZIP FB2 format not recognized");

  const auto misleading = fixtures.write("actually.xml", fb2());

  checkFb2(readBookMetadata(misleading));
  check(!isLibraryBookPath(misleading), "Library suffix filtering used file contents");

  const auto empty = fixtures.write(fs::path(u8"Название.txt"), "No metadata");
  const auto fallback = readBookMetadata(empty);

  check(fallback.title == "Название" && !fallback.embedded && !fallback.diagnostic.empty(),
        "Unicode fallback mismatch");
  check(!isLibraryBookPath(fixtures.write("cover.png", "")), "Standalone image admitted as book");
  check(!isLibraryBookPath(fixtures.root), "Directory admitted as book");
}

void utf16Metadata(Fixtures &fixtures) {
  // ASCII XML in UTF-16BE tests boundary detection and pugixml's native decoder.
  const std::string xml = "<?xml version='1.0' encoding='UTF-16'?><FictionBook><description><title-info>"
                          "<book-title>UTF16</book-title><lang>en</lang></title-info></description><body>";
  std::string bytes("\xfe\xff", 2);

  for (const auto ch : xml) {
    bytes += '\0';
    bytes += ch;
  }

  const auto result = readBookMetadata(fixtures.write("utf16.fb2", bytes));

  check(result.embedded && result.title == "UTF16" && result.language == "en", "UTF16 FB2 metadata mismatch");
}

void packageMetadata(Fixtures &fixtures) {
  const std::string container = "<c:container xmlns:c='urn:oasis:names:tc:opendocument:xmlns:container'><c:rootfiles>"
                                "<c:rootfile full-path='OPS/book%20data.opf'/></c:rootfiles></c:container>";
  const std::string opf =
    "<o:package xmlns:o='http://www.idpf.org/2007/opf' xmlns:d='http://purl.org/dc/elements/1.1/'>"
    "<o:metadata><d:creator>Author first</d:creator><d:title>EPUB title</d:title><d:title>Other title</d:title>"
    "<d:language>fr</d:language><d:identifier id='isbn'>9781234567890</d:identifier>"
    "<o:meta property='identifier-type' refines='#isbn' scheme='onix:codelist5'>15</o:meta>"
    "<o:meta property='group-position' refines='#series'>3</o:meta>"
    "<o:meta property='belongs-to-collection' id='series'>Collection</o:meta></o:metadata></o:package>";
  const auto path = fixtures.zip("misleading.cbz", {{"META-INF/container.xml", container},
                                                    {"OPS/book data.opf", opf},
                                                    {"OPS/huge.xhtml", std::string(8 * 1024 * 1024, 'x')}});
  const auto result = readBookMetadata(path);

  check(result.format == "EPUB" && result.title == "EPUB title" && result.embedded, "EPUB package/title mismatch");
  check(result.authors == std::vector<std::string>{"Author first"} && result.language == "fr",
        "EPUB author/language mismatch");
  check(result.series == "Collection" && result.volume == "3", "EPUB collection refinement mismatch");
  check(result.identifiers.size() == 1 && result.identifiers[0].scheme == "ISBN", "EPUB identifier refinement missing");

  const std::string core =
    "<c:coreProperties xmlns:c='http://schemas.openxmlformats.org/package/2006/metadata/core-properties' "
    "xmlns:d='http://purl.org/dc/elements/1.1/'><d:title>Office</d:title><d:creator>A</d:creator>"
    "<d:language>de</d:language><d:identifier>doc-id</d:identifier></c:coreProperties>";
  const auto docx =
    readBookMetadata(fixtures.zip("office.docx", {{"word/document.xml", "unparsed"}, {"docProps/core.xml", core}}));

  check(docx.format == "DOCX" && docx.title == "Office" && docx.authors == std::vector<std::string>{"A"} &&
          docx.language == "de" && docx.identifiers.size() == 1,
        "DOCX core metadata mismatch");

  const std::string meta =
    "<o:document-meta xmlns:o='urn:oasis:names:tc:opendocument:xmlns:office:1.0' "
    "xmlns:d='http://purl.org/dc/elements/1.1/' xmlns:m='urn:oasis:names:tc:opendocument:xmlns:meta:1.0'>"
    "<o:meta><d:title>OpenDocument</d:title><m:initial-creator>Original</m:initial-creator>"
    "<d:language>es</d:language></o:meta></o:document-meta>";
  const auto odt = readBookMetadata(fixtures.zip("office.odt", {{"content.xml", "unparsed"}, {"meta.xml", meta}}));

  check(odt.format == "ODT" && odt.title == "OpenDocument" && odt.authors == std::vector<std::string>{"Original"} &&
          odt.language == "es",
        "ODT metadata mismatch");
}

void failureBoundaries(Fixtures &fixtures) {
  const auto malformed =
    readBookMetadata(fixtures.write("broken.fb2", "<FictionBook><description><title-info></description>"));

  check(!malformed.embedded && malformed.title == "broken" && !malformed.diagnostic.empty(),
        "Malformed metadata did not fallback");

  const auto noDescription = readBookMetadata(fixtures.write("missing.fb2", "<FictionBook><body><description/>"));

  check(!noDescription.embedded && !noDescription.diagnostic.empty(), "Body metadata was admitted");

  const auto traversal =
    fixtures.zip("traversal.epub", {{"../unsafe", "x"}, {"docProps/core.xml", "<coreProperties/>"}});

  check(!readBookMetadata(traversal).embedded && !readBookMetadata(traversal).diagnostic.empty(),
        "ZIP traversal admitted");

  const auto uriTraversal =
    fixtures.zip("uri.epub", {{"META-INF/container.xml",
                               "<container><rootfiles><rootfile full-path='%2e%2e/book.opf'/></rootfiles></container>"},
                              {"book.opf", "<package/>"}});

  check(!readBookMetadata(uriTraversal).diagnostic.empty(), "EPUB URI traversal admitted");

  MetadataLimits limits;
  const auto file = fixtures.write("budget.fb2", fb2());

  limits.maxReadBytes = 1;
  check(!readBookMetadata(file, limits).diagnostic.empty(), "Read budget was not enforced");
  limits = {};
  limits.maxMetadataBytes = 32;
  check(!readBookMetadata(file, limits).diagnostic.empty(), "FB2 prefix budget was not enforced");

  const auto archive = fixtures.zip("oversize.docx", {{"docProps/core.xml", std::string(1024 * 1024, 'x')}});

  limits.maxMetadataBytes = 4096;
  check(!readBookMetadata(archive, limits).diagnostic.empty(), "Expanded ZIP metadata budget was not enforced");
  limits = {};
  limits.maxZipEntries = 0;
  check(!readBookMetadata(archive, limits).diagnostic.empty(), "ZIP entry budget was not enforced");
  limits = {};
  limits.maxTextBytes = 3;

  const auto shortText = readBookMetadata(file, limits);

  check(shortText.title == "Н" && shortText.authors[0].size() <= 3, "UTF8 field cap split a scalar");

  const auto signature = readBookMetadata(fixtures.write("false.fb2", "%PDF-1.7\n"));

  check(signature.format == "PDF" && !signature.embedded, "Strong signature did not override extension");

  auto encrypted = fixtures.zip("encrypted.zip", {{"book.fb2", fb2()}});
  std::ifstream input(encrypted, std::ios::binary);
  std::string encryptedBytes((std::istreambuf_iterator<char>(input)), {});

  input.close();

  for (std::size_t offset = 0; offset + 10 < encryptedBytes.size(); ++offset) {
    if (encryptedBytes.compare(offset, 4, std::string_view("PK\1\2", 4)) == 0) {
      encryptedBytes[offset + 8] |= 1;
    }
  }

  const auto encryptedResult = readBookMetadata(fixtures.write("encrypted-flags.zip", encryptedBytes));

  check(!encryptedResult.embedded && !encryptedResult.diagnostic.empty(), "Encrypted ZIP was admitted");

  std::stop_source cancel;

  cancel.request_stop();

  try {
    (void)readBookMetadata(file, {}, cancel.get_token());
    check(false, "Cancellation was swallowed");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::IO_ERROR && std::string_view(error.what()) == "Metadata read cancelled",
          "Cancellation category mismatch");
  }

  try {
    (void)readBookMetadata(fixtures.root / "absent.fb2");
    check(false, "Missing source returned fallback");
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::IO_ERROR, "Missing source error category mismatch");
  }
}

std::size_t outputBytes(const BookMetadata &metadata) {
  std::size_t total = metadata.title.size() + metadata.series.size() + metadata.volume.size() +
                      metadata.language.size() + metadata.format.size() + metadata.diagnostic.size();

  for (const auto &author : metadata.authors) {
    total += author.size();
  }

  for (const auto &identifier : metadata.identifiers) {
    total += identifier.scheme.size() + identifier.value.size();
  }

  return total;
}

void outputLimits(Fixtures &fixtures) {
  auto package = [&](const fs::path &name, const std::string &fields) {
    return fixtures.zip(
      name, {{"META-INF/container.xml", "<container><rootfiles><rootfile full-path='book.opf'/>"
                                        "</rootfiles></container>"},
             {"book.opf", "<package><metadata><title>Embedded</title>" + fields + "</metadata></package>"}});
  };
  auto repeat = [](std::string_view field, std::size_t count) {
    std::string result;

    for (std::size_t index = 0; index < count; ++index) {
      result += field;
    }

    return result;
  };
  auto checkFallback = [](const BookMetadata &metadata, std::string_view title, const MetadataLimits &limits) {
    check(!metadata.embedded && metadata.authors.empty() && metadata.identifiers.empty(),
          "Output limit left partial embedded metadata");
    check(metadata.title == title && !metadata.diagnostic.empty() && metadata.diagnostic.size() <= 4096,
          "Output limit fallback/diagnostic mismatch");
    check(outputBytes(metadata) <= limits.maxRetainedBytes, "Returned text exceeded aggregate byte cap");
  };
  const MetadataLimits defaults;
  const auto admittedAuthors = readBookMetadata(package("authors-at.epub", repeat("<creator>A</creator>", 32)));

  check(admittedAuthors.embedded && admittedAuthors.authors.size() == 32, "Exact default author count cap rejected");
  checkFallback(readBookMetadata(package("authors-over.epub", repeat("<creator>A</creator>", 33))), "authors-over",
                defaults);

  const auto admittedIds =
    readBookMetadata(package("ids-at.epub", repeat("<identifier scheme='ISBN'>id</identifier>", 32)));

  check(admittedIds.embedded && admittedIds.identifiers.size() == 32, "Exact default identifier count cap rejected");
  checkFallback(readBookMetadata(package("ids-over.epub", repeat("<identifier>id</identifier>", 33))), "ids-over",
                defaults);

  MetadataLimits limits;

  limits.maxAuthors = 2;
  limits.maxIdentifiers = 2;
  checkFallback(readBookMetadata(package("authors-config.epub", repeat("<creator>A</creator>", 3)), limits),
                "authors-config", limits);
  checkFallback(readBookMetadata(package("ids-config.epub", repeat("<identifier>id</identifier>", 3)), limits),
                "ids-config", limits);

  const auto retained = package("retained.epub", repeat("<creator>" + std::string(4096, 'a') + "</creator>", 16));

  checkFallback(readBookMetadata(retained), "retained", defaults);
  limits = {};
  limits.maxRetainedBytes = 128;
  checkFallback(readBookMetadata(package("small-retained.epub", "<identifier scheme='" + std::string(96, 's') + "'>" +
                                                                  std::string(96, 'v') + "</identifier>"),
                                 limits),
                "small-retained", limits);

  limits.maxRetainedBytes = 0;

  const auto empty = readBookMetadata(retained, limits);

  check(!empty.embedded && outputBytes(empty) == 0, "Zero retained byte cap returned text");
}

void valueOwnership() {
  BookMetadata original;

  original.title = "Title";
  original.authors = {"Author"};
  original.series = "Series";
  original.volume = "2";
  original.language = "en";
  original.format = "EPUB";
  original.identifiers = {{"ISBN", "123"}};
  original.embedded = true;
  original.diagnostic = "Diagnostic";

  auto same = [](const BookMetadata &left, const BookMetadata &right) {
    if (left.title != right.title || left.authors != right.authors || left.series != right.series ||
        left.volume != right.volume || left.language != right.language || left.format != right.format ||
        left.embedded != right.embedded || left.diagnostic != right.diagnostic ||
        left.identifiers.size() != right.identifiers.size()) {
      return false;
    }

    for (std::size_t index = 0; index < left.identifiers.size(); ++index) {
      if (left.identifiers[index].scheme != right.identifiers[index].scheme ||
          left.identifiers[index].value != right.identifiers[index].value) {
        return false;
      }
    }

    return true;
  };
  const auto expected = original;
  auto copied = original;

  copied.title = "Copy";
  copied.authors[0] = "Changed author";
  copied.identifiers[0].value = "Changed identifier";
  check(same(original, expected), "Metadata copy shares mutable storage");

  auto moved = std::move(original);
  const BookMetadata empty;

  check(same(moved, expected) && same(original, empty), "Metadata move construction lost fields or ownership");

  const auto previous = copied;

  copied = std::move(moved);
  check(same(copied, expected) && same(moved, previous), "Metadata move assignment did not exchange every field");

  original = copied;
  check(same(original, expected), "Metadata copy assignment lost fields");
  original.authors[0] = "Independent";
  check(same(copied, expected), "Metadata copy assignment shares mutable storage");
}
} // namespace

int main() {
  try {
    Fixtures fixtures;

    fb2Metadata(fixtures);
    utf16Metadata(fixtures);
    packageMetadata(fixtures);
    failureBoundaries(fixtures);
    outputLimits(fixtures);
    valueOwnership();
    std::cout << "Book metadata tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
