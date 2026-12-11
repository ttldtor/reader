// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/book_details.hpp"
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

const std::string DESCRIPTION = "<description><title-info><book-title>Тест</book-title>"
                                "<author><first-name>Иван</first-name><last-name>Петров</last-name></author>"
                                "<annotation><p>First &amp; second</p><p>Другая строка</p></annotation>"
                                "<coverpage><image l:href='#cover'/></coverpage></title-info></description>";
const std::string FB2 = "<?xml version='1.0'?><FictionBook xmlns='http://www.gribuser.ru/xml/fictionbook/2.0' "
                        "xmlns:l='http://www.w3.org/1999/xlink'>" +
                        DESCRIPTION +
                        "<body><section><p>Text</p></section></body><binary id='cover' "
                        "content-type='image/png'>AQIDBA==</binary></FictionBook>";
const std::string CONTAINER = "<container xmlns='urn:oasis:names:tc:opendocument:xmlns:container'>"
                              "<rootfiles><rootfile full-path='OPS/book.opf'/></rootfiles></container>";
const std::string OPF = "<package xmlns='http://www.idpf.org/2007/opf' xmlns:dc='http://purl.org/dc/elements/1.1/'>"
                        "<metadata><dc:title>Book title</dc:title><dc:creator>Автор</dc:creator><dc:description>One "
                        "&amp; two</dc:description>"
                        "<meta name='cover' content='cover-id'/></metadata><manifest>"
                        "<item id='cover-id' href='images/cover.png' media-type='image/png'/></manifest></package>";

void testBook(const fs::path &path) {
  const auto details = readBookDetails(path);
  check(details.metadata.title == "Тест", "FB2 metadata lost");
  check(details.metadata.authors.size() == 1, "FB2 author lost");
  check(details.description == "First & second\nДругая строка", "FB2 paragraph description incorrect");
  check(details.cover && details.cover->bytes == std::vector<std::uint8_t>({1, 2, 3, 4}) &&
          details.cover->mediaType == "image/png",
        "FB2 cover incorrect");
  check(details.diagnostic.empty(), "Unexpected FB2 diagnostic");
}

void tests() {
  Fixtures f;
  const auto fb2 = f.write("book.fb2", FB2);
  testBook(fb2);
  testBook(f.zip("book.fb2.zip", {{"book.fb2", FB2}}));
  const auto before = [&] {
    std::ifstream in(fb2, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }();
  check(before == FB2, "Read changed book bytes");
  const auto epub = f.zip("book.epub", {{"META-INF/container.xml", CONTAINER},
                                        {"OPS/book.opf", OPF},
                                        {"OPS/images/cover.png", std::string("\x01\x02\x03", 3)}});
  const auto book = readBookDetails(epub);
  check(book.metadata.title == "Book title" && book.metadata.authors.size() == 1, "EPUB metadata lost");
  check(book.description == "One & two", "EPUB description incorrect");
  check(book.cover && book.cover->bytes == std::vector<std::uint8_t>({1, 2, 3}), "EPUB cover incorrect");
  auto opf3 = OPF;
  const auto item = opf3.find("id='cover-id'");
  opf3.insert(item, "properties='cover-image' ");
  const auto epub3 = f.zip(
    "epub3.epub",
    {{"META-INF/container.xml", CONTAINER}, {"OPS/book.opf", opf3}, {"OPS/images/cover.png", std::string("abc")}});
  check(readBookDetails(epub3).cover.has_value(), "EPUB3 cover-image not resolved");
  auto competing = OPF;
  competing.insert(competing.find("</manifest>"),
                   "<item id='new' properties='nav cover-image' href='new.jpg' media-type='image/jpeg'/>");
  const auto priority = f.zip("priority.epub", {{"META-INF/container.xml", CONTAINER},
                                                {"OPS/book.opf", competing},
                                                {"OPS/images/cover.png", "legacy"},
                                                {"OPS/new.jpg", "modern"}});
  const auto preferred = readBookDetails(priority);
  check(preferred.cover && preferred.cover->mediaType == "image/jpeg" &&
          preferred.cover->bytes == std::vector<std::uint8_t>({'m', 'o', 'd', 'e', 'r', 'n'}),
        "EPUB3 cover-image did not take precedence over legacy cover");

  auto nestedContainer = CONTAINER;
  nestedContainer.replace(nestedContainer.find("OPS/book.opf"), 12, "OPS/Text/book.opf");
  for (const std::string href : {"../Images/c.jpg", "x/../Images/c.jpg", "./../Images/c.jpg", "%2e%2e/Images/c.jpg"}) {
    auto opf = OPF;
    opf.replace(opf.find("images/cover.png"), 16, href);
    const auto zip = f.zip("relative.epub", {{"META-INF/container.xml", nestedContainer},
                                             {"OPS/Text/book.opf", opf},
                                             {"OPS/Images/c.jpg", "cover"},
                                             {"OPS/Text/Images/c.jpg", "cover"}});
    const auto relative = readBookDetails(zip);
    check(relative.cover && relative.cover->bytes == std::vector<std::uint8_t>({'c', 'o', 'v', 'e', 'r'}),
          "Safe parent or dot segment cover URI rejected");
  }

  const std::string longBase = std::string(4096, 'a') + '/' + std::string(4095, 'b');
  check(longBase.size() == 8192, "Boundary fixture has wrong prefix length");
  auto longContainer = CONTAINER;
  longContainer.replace(longContainer.find("OPS/book.opf"), 12, longBase + "/book.opf");
  auto shortCover = OPF;
  shortCover.replace(shortCover.find("images/cover.png"), 16, "x");
  const auto longPath =
    f.zip("long-path.epub", {{"META-INF/container.xml", longContainer}, {longBase + "/book.opf", shortCover}});
  const auto longResult = readBookDetails(longPath);
  check(!longResult.cover && longResult.diagnostic.find("path length limit") != std::string::npos,
        "8192-byte prefix plus separator did not hit path length admission");

  const std::string ascii = "<?xml version='1.0'?><FictionBook><description><title-info>"
                            "<book-title>UTF16</book-title><annotation><p>UTF16 ~ text</p></annotation>"
                            "<coverpage><image href='#c'/></coverpage></title-info></description>"
                            "<body><p>~</p></body><binary id='c' content-type='image/jpeg'>AQID</binary>"
                            "</FictionBook>";
  for (const int width : {2, 4}) {
    for (const bool littleEndian : {false, true}) {
      std::string encoded = width == 2     ? (littleEndian ? std::string("\xff\xfe", 2) : std::string("\xfe\xff", 2))
                            : littleEndian ? std::string("\xff\xfe\0\0", 4)
                                           : std::string("\0\0\xfe\xff", 4);
      for (const char ch : ascii) {
        const unsigned scalar = ch == '~' ? 0x043c : static_cast<unsigned char>(ch);
        for (int i = 0; i < width; ++i) {
          const auto shift = 8 * (littleEndian ? i : width - 1 - i);
          encoded += static_cast<char>((scalar >> shift) & 0xff);
        }
      }
      const auto path = f.write(std::to_string(width) + (littleEndian ? "le.fb2" : "be.fb2"), encoded);
      const auto utf = readBookDetails(path);
      check(utf.metadata.title == "UTF16" && utf.description == "UTF16 м text" && utf.cover &&
              utf.cover->bytes == std::vector<std::uint8_t>({1, 2, 3}),
            "UTF-16/32 non-ASCII characters were mistaken for XML delimiters");
    }
  }

  auto deepBody = FB2;
  deepBody.insert(deepBody.find("<body>"), "<!-- <binary id='cover'>bogus</binary> -->");
  deepBody.insert(deepBody.find("<p>Text</p>"), "<![CDATA[<binary id='cover'>bogus</binary>]]>");
  testBook(f.write("scan.fb2", deepBody));

  auto largeBody = FB2;
  largeBody.insert(largeBody.find("<body>") + 6, 48 * 1024, 'x');
  BookDetailsLimits scanLimit;
  scanLimit.maxReadBytes = 24 * 1024;
  const auto beyond = readBookDetails(f.write("bounded.fb2", largeBody), scanLimit);
  check(!beyond.cover && !beyond.description.empty() && !beyond.diagnostic.empty(),
        "Body scan did not stop safely before distant cover");
  const auto boundedZip = readBookDetails(f.zip("bounded.zip", {{"book.fb2", largeBody}}), scanLimit);
  check(!boundedZip.cover && !boundedZip.description.empty() && !boundedZip.diagnostic.empty(),
        "Compressed FB2 scan did not stop before distant cover");
  auto bad = FB2;
  bad.replace(bad.find("AQIDBA=="), 8, "AQIDBA=$");
  const auto invalid = readBookDetails(f.write("bad.fb2", bad));
  check(!invalid.cover && !invalid.diagnostic.empty() && invalid.metadata.title == "Тест" &&
          !invalid.description.empty(),
        "Invalid cover did not preserve metadata and text");
  BookDetailsLimits cap;
  cap.maxCoverBytes = 2;
  const auto limited = readBookDetails(fb2, cap);
  check(!limited.cover && !limited.diagnostic.empty() && !limited.description.empty(), "Cover byte cap ignored");
  cap = {};
  cap.maxDescriptionBytes = 19;
  const auto clipped = readBookDetails(fb2, cap);
  check(clipped.description.size() <= 19 && clipped.cover.has_value(), "Description cap ignored");
  cap = {};
  cap.maxReadBytes = 64;
  const auto shortRead = readBookDetails(fb2, cap);
  check(!shortRead.cover && !shortRead.diagnostic.empty(), "Read cap ignored");
  cap = {};
  cap.metadata.maxMetadataBytes = 128;
  const auto oversizedMetadata = readBookDetails(fb2, cap);
  check(oversizedMetadata.description.empty() && !oversizedMetadata.cover && !oversizedMetadata.diagnostic.empty(),
        "Details parsed FB2 description beyond the metadata byte cap");
  auto deeplyNested = FB2;
  const auto annotation = deeplyNested.find("<annotation>") + std::string("<annotation>").size();
  deeplyNested.insert(annotation, std::string(70, '<'));
  deeplyNested.replace(annotation, 70, std::string(70, 'x'));
  for (int i = 0; i < 70; ++i)
    deeplyNested.insert(annotation, "<a>");
  auto annotationEnd = deeplyNested.find("</annotation>");
  for (int i = 0; i < 70; ++i) {
    deeplyNested.insert(annotationEnd, "</a>");
    annotationEnd += 4;
  }
  const auto depthLimited = readBookDetails(f.write("deep.fb2", deeplyNested));
  check(depthLimited.description.empty() && depthLimited.diagnostic.find("depth") != std::string::npos,
        "Deep FB2 description was parsed without depth admission");
  auto manyNodes = FB2;
  const auto manyPos = manyNodes.find("<annotation>") + std::string("<annotation>").size();
  std::string nodes;
  for (int i = 0; i < 10001; ++i)
    nodes += "<p>x</p>";
  manyNodes.insert(manyPos, nodes);
  const auto nodesLimited = readBookDetails(f.write("many.fb2", manyNodes));
  check(nodesLimited.description.empty() && nodesLimited.diagnostic.find("node") != std::string::npos,
        "FB2 description was parsed without node admission");
  auto dangerous = OPF;
  dangerous.replace(dangerous.find("images/cover.png"), 16, "../../outside.png");
  const auto badpath = f.zip("bad-path.epub", {{"META-INF/container.xml", CONTAINER}, {"OPS/book.opf", dangerous}});
  const auto unsafe = readBookDetails(badpath);
  check(!unsafe.cover && !unsafe.diagnostic.empty() && unsafe.metadata.title == "Book title",
        "Unsafe EPUB path accepted");
  for (const std::string href :
       {"%2e%2e/%2e%2e/outside.png", "http://example.test/cover.png", "/absolute.png", "images%2f..%2foutside.png",
        "images/cover.png?x=1", "images%5cfoo.png", "images%252fcover.png", "images//cover.png"}) {
    auto opf = OPF;
    opf.replace(opf.find("images/cover.png"), 16, href);
    const auto zip = f.zip("unsafe.epub", {{"META-INF/container.xml", CONTAINER}, {"OPS/book.opf", opf}});
    const auto rejected = readBookDetails(zip);
    check(!rejected.cover && !rejected.diagnostic.empty(), "Unsafe encoded or external cover URI accepted");
  }
  const auto plain = readBookDetails(f.write("plain.txt", "Plain text"));
  check(!plain.cover && !plain.diagnostic.empty() && plain.metadata.title == "plain",
        "Unsupported format fallback lost");
  std::stop_source stopped;
  stopped.request_stop();
  bool cancelled{};
  try {
    (void)readBookDetails(fb2, {}, stopped.get_token());
  } catch (const ReaderError &e) {
    cancelled = e.code == ErrorCode::IO_ERROR;
  }
  check(cancelled, "Cancelled read succeeded");
}
} // namespace

int main() {
  try {
    tests();
    std::cout << "Local book details tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
