#include "reader/document.hpp"

#include <filesystem>
#include <iostream>
#include <string>

namespace {
void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::string textOf(const reader::Document &document) {
  std::string result;

  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans)
        result += span.text;
      result += '\n';
    }
  }

  return result;
}

std::string blockText(const reader::Document &document, std::size_t index) {
  check(index < document.blocks.size(), "Navigation target must name a real source block");

  std::string text;

  if (const auto *paragraph = std::get_if<reader::Paragraph>(&document.blocks[index])) {
    for (const auto &span : paragraph->spans)
      text += span.text;
  }

  return text;
}

void checkLink(const reader::Document &document, std::string_view caption, std::string_view expectedText) {
  for (const auto &block : document.blocks) {
    if (const auto *paragraph = std::get_if<reader::Paragraph>(&block)) {
      for (const auto &span : paragraph->spans) {
        if (span.text.find(caption) == std::string::npos)
          continue;

        check(!span.link.empty(), "Internal note text must retain a navigation target");

        const auto found = document.anchors.find(span.link);

        check(found != document.anchors.end(), "Internal note target must resolve");
        check(blockText(document, found->second).find(expectedText) != std::string::npos,
              "Note target must resolve to the original note source block");
        return;
      }
    }
  }

  throw std::runtime_error("Expected linked note caption is missing");
}

void checkContents(const reader::Document &document, std::size_t index, std::string_view caption,
                   std::string_view expectedText, unsigned depth) {
  check(index < document.contents.size(), "Expected original contents entry is missing");

  const auto &entry = document.contents[index];
  const auto found = document.anchors.find(entry.target);

  check(entry.title == caption, "Original contents caption must be preserved");
  check(entry.depth == depth, "Original contents hierarchy must be preserved");
  check(found != document.anchors.end(), "Contents target must resolve");
  check(blockText(document, found->second).find(expectedText) != std::string::npos,
        "Contents target must resolve to its original source block");
}

void checkPicture(const reader::Document &document) {
  bool found{};

  for (const auto &block : document.blocks) {
    if (const auto *picture = std::get_if<reader::ImageBlock>(&block)) {
      const auto resource = document.resources.find(picture->resource);

      check(resource != document.resources.end(), "Image resource must be owned by the document");
      check(resource->second.mediaType == "image/png", "Fixture picture MIME must be PNG");
      check(resource->second.bytes.size() > 32 && resource->second.bytes[0] == 137,
            "Fixture picture must retain real encoded PNG bytes");
      found = true;
    }
  }

  check(found, "Expected a real illustration in the document block stream");
}

void expectError(const std::filesystem::path &path, reader::ErrorCode code, reader::Limits limits = {}) {
  try {
    (void)reader::loadBook(path, limits);
  } catch (const reader::ReaderError &error) {
    check(error.code == code, error.what());
    return;
  }

  throw std::runtime_error("Expected ReaderError was not thrown");
}
} // namespace

int main(int argc, char **argv) {
  try {
    const auto samples =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(READER_SOURCE_DIR) / "samples";

    unsigned navigationFailures{};

    for (const auto *name : {"format-note-hash.epub", "format-heading-collision.epub"}) {
      try {
        const auto document = reader::loadBook(samples / name);

        if (std::string_view(name) == "format-note-hash.epub") {
          checkLink(document, "Reserved-name note", "Reserved-name footnote source text.");
        } else {
          checkLink(document, "Collision note", "Authored footnote source text.");
          checkContents(document, 0, "Generated heading", "Generated heading", 0);
        }
      } catch (const std::exception &error) {
        std::cerr << name << ": " << error.what() << '\n';
        ++navigationFailures;
      }
    }

    check(navigationFailures == 0, "Navigation regressions must pass independently");

    const auto reserved = reader::loadBook(samples / "format-note-reserved.epub");
    const auto fb2Collision = reader::loadBook(samples / "format-heading-collision.fb2");
    const auto mobiCollision = reader::loadBook(samples / "format-heading-collision.mobi");

    checkLink(reserved, "Reserved-name note", "Reserved-name footnote source text.");
    checkLink(fb2Collision, "note one", "Footnote source text.");
    checkLink(mobiCollision, "MOBI note", "MOBI footnote source text.");

    for (const auto *name : {"format-original.fb2", "format-original.fb2.zip"}) {
      const auto document = reader::loadBook(samples / name);
      const auto text = textOf(document);

      check(document.title == "Original fixture", "FB2 title must be extracted across XML namespaces");
      check(document.author == "Ada Reader", "FB2 author must be extracted");
      check(text.find("First bold & ") != std::string::npos,
            "FB2 emphasis and entities must preserve logical text");
      check(text.find("Nested chapter source text.") < text.find("Footnote source text."),
            "FB2 notes must follow the complete main reading stream");
      check(std::get<reader::Paragraph>(document.blocks.front()).heading == 1,
            "FB2 title paragraph must retain heading semantics");
      checkPicture(document);
      checkLink(document, "note one", "Footnote source text.");
      checkContents(document, 0, "First heading", "First heading", 0);
      checkContents(document, 1, "Nested heading", "Nested heading", 1);
    }

    const auto epub = reader::loadBook(samples / "format-original.epub");
    const auto epubText = textOf(epub);

    check(epubText.find("Spine first") < epubText.find("Spine second"),
          "EPUB follows spine order, not manifest or filename order");
    check(epubText.find("Entity & ") != std::string::npos, "EPUB entities must decode");
    checkPicture(epub);
    checkLink(epub, "EPUB note", "EPUB footnote source text.");
    checkContents(epub, 0, "Original chapter One", "Spine first", 0);
    checkContents(epub, 1, "Original chapter Two", "Spine second", 1);

    const auto ncx = reader::loadBook(samples / "format-ncx.epub");
    const auto headings = reader::loadBook(samples / "format-heading.epub");

    checkContents(ncx, 0, "NCX chapter One", "Spine first", 0);
    checkContents(ncx, 1, "NCX chapter Two", "Spine second", 1);
    checkContents(headings, 0, "Spine first", "Spine first", 0);
    checkContents(headings, 1, "Spine second", "Spine second", 1);

    const auto mobi = reader::loadBook(samples / "format-original.mobi");

    check(textOf(mobi).find("Malformed bold & text") != std::string::npos,
          "MOBI malformed HTML must retain decoded text");
    checkPicture(mobi);
    checkLink(mobi, "MOBI note", "MOBI footnote source text.");
    checkContents(mobi, 0, "MOBI original", "MOBI original", 0);

    const auto filepos = reader::loadBook(samples / "format-filepos.mobi");

    checkLink(filepos, "MOBI note", "MOBI footnote source text.");

    const auto palmdoc = reader::loadBook(samples / "format-palmdoc.mobi");

    check(textOf(palmdoc) == textOf(mobi),
          "PalmDOC compression must preserve the independently generated logical text");
    checkPicture(palmdoc);

    const auto cp1252 = reader::loadBook(samples / "format-cp1252.mobi");

    check(textOf(cp1252).find("caf\xC3\xA9 \xE2\x82\xAC") != std::string::npos,
          "MOBI CP1252 must convert to UTF-8");
    checkPicture(cp1252);

    const auto kf8 = reader::loadBook(samples / "format-kf8.azw3");

    check(textOf(kf8).find("KF8 original") != std::string::npos, "Standalone KF8 text must load");
    checkPicture(kf8);
    checkLink(kf8, "KF8 note", "KF8 footnote source text.");
    checkContents(kf8, 0, "KF8 original", "KF8 original", 0);

    const auto unicodeFb2 = reader::loadBook(samples / std::filesystem::path(u8"format-кириллица.fb2"));
    const auto unicodeMobi = reader::loadBook(samples / std::filesystem::path(u8"format-кириллица.mobi"));

    checkPicture(unicodeFb2);
    checkPicture(unicodeMobi);

    for (const auto *name : {"format-invalid.fb2", "format-invalid.epub", "format-invalid.mobi"}) {
      expectError(samples / name, reader::ErrorCode::INVALID_DOCUMENT);
    }

    expectError(samples / "format-drm.epub", reader::ErrorCode::UNSUPPORTED_DRM);
    expectError(samples / "format-drm.mobi", reader::ErrorCode::UNSUPPORTED_DRM);
    expectError(samples / "format-traversal.epub", reader::ErrorCode::INVALID_DOCUMENT);
    expectError(samples / "format-remote.epub", reader::ErrorCode::INVALID_DOCUMENT);

    reader::Limits limits;

    limits.maxFileBytes = 16;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxExpandedBytes = 16;
    expectError(samples / "format-original.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    expectError(samples / "format-original.mobi", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxImageBytes = 8;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    expectError(samples / "format-original.epub", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    expectError(samples / "format-original.mobi", reader::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxBlocks = 1;
    expectError(samples / "format-original.fb2", reader::ErrorCode::LIMIT_EXCEEDED, limits);

    std::cout << "Format fixtures, pictures, spine order, malformed content, DRM and limits passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Format test failure: " << error.what() << '\n';
    return 1;
  }
}
