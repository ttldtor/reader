#include <mobi/book.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

Bytes read(const std::filesystem::path &path) {
  std::ifstream stream(path, std::ios::binary);

  if (!stream) {
    throw std::runtime_error("Cannot open test fixture");
  }

  return {std::istreambuf_iterator<char>(stream), {}};
}

std::uint32_t get(const Bytes &bytes, std::size_t offset) {
  return (std::uint32_t(bytes.at(offset)) << 24) | (std::uint32_t(bytes.at(offset + 1)) << 16) |
         (std::uint32_t(bytes.at(offset + 2)) << 8) | bytes.at(offset + 3);
}

void put(Bytes &bytes, std::size_t offset, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) {
    bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (24 - i * 8));
  }
}

std::vector<Bytes> unpack(const Bytes &bytes) {
  const auto count = (unsigned(bytes[76]) << 8) | bytes[77];
  std::vector<Bytes> records;

  for (unsigned index = 0; index < count; ++index) {
    const auto start = get(bytes, 78 + index * 8);
    const auto end = index + 1 == count ? bytes.size() : get(bytes, 78 + (index + 1) * 8);

    records.emplace_back(bytes.begin() + start, bytes.begin() + static_cast<std::ptrdiff_t>(end));
  }

  return records;
}

Bytes pack(const Bytes &original, const std::vector<Bytes> &records) {
  Bytes result(original.begin(), original.begin() + 78);

  result.resize(78 + records.size() * 8 + 2);
  result[76] = static_cast<std::uint8_t>(records.size() >> 8);
  result[77] = static_cast<std::uint8_t>(records.size());

  for (std::size_t index = 0; index < records.size(); ++index) {
    put(result, 78 + index * 8, static_cast<std::uint32_t>(result.size()));
    result.insert(result.end(), records[index].begin(), records[index].end());
  }

  return result;
}

void exth(Bytes &header, const std::vector<std::pair<unsigned, Bytes>> &entries) {
  const auto titleStart = get(header, 84);
  const auto titleLength = get(header, 88);
  const Bytes title(header.begin() + titleStart, header.begin() + titleStart + titleLength);
  const auto headerLength = 16 + get(header, 20);

  header.resize(headerLength + 12);
  std::copy_n("EXTH", 4, header.begin() + headerLength);
  put(header, 128, 0x40);
  put(header, headerLength + 8, static_cast<std::uint32_t>(entries.size()));

  for (const auto &[type, data] : entries) {
    const auto offset = header.size();

    header.resize(offset + 8);
    put(header, offset, type);
    put(header, offset + 4, static_cast<std::uint32_t>(data.size() + 8));
    header.insert(header.end(), data.begin(), data.end());
  }

  put(header, headerLength + 4, static_cast<std::uint32_t>(header.size() - headerLength));
  put(header, 84, static_cast<std::uint32_t>(header.size()));
  header.insert(header.end(), title.begin(), title.end());
}

void variable(Bytes &bytes, std::uint32_t value) {
  std::uint8_t groups[5]{};
  unsigned count = 0;

  do {
    groups[count++] = static_cast<std::uint8_t>(value & 0x7f);
    value >>= 7;
  } while (value != 0);

  while (count != 0) {
    --count;
    bytes.push_back(groups[count] | (count == 0 ? 0x80 : 0));
  }
}

Bytes ncxBook(const Bytes &original, unsigned childParent = 0) {
  std::vector<Bytes> records;

  for (unsigned index = 0; index < 3; ++index) {
    const auto start = get(original, 78 + index * 8);
    const auto end = index == 2 ? original.size() : get(original, 78 + (index + 1) * 8);

    records.emplace_back(original.begin() + start, original.begin() + static_cast<std::ptrdiff_t>(end));
  }

  put(records[0], 244, 3);

  // A complete independently specified INDX/TAGX/CNCX navigation table.
  Bytes index(88);

  std::copy_n("INDX", 4, index.begin());
  put(index, 4, 56);
  put(index, 24, 1);
  put(index, 28, 65001);
  put(index, 52, 1);
  std::copy_n("TAGX", 4, index.begin() + 56);
  put(index, 60, 32);
  put(index, 64, 1);

  const Bytes tags{1, 1, 1, 0, 3, 1, 2, 0, 4, 1, 4, 0, 21, 1, 8, 0, 0, 0, 0, 1};

  std::copy(tags.begin(), tags.end(), index.begin() + 68);
  records.push_back(std::move(index));

  Bytes data(56);
  const auto childOffset = 56u + 6u;

  std::copy_n("INDX", 4, data.begin());
  put(data, 4, 56);
  put(data, 24, 2);
  data.insert(data.end(), {1, '0', 7});
  variable(data, 0); // text position
  variable(data, 0); // CNCX string offset
  variable(data, 0); // heading level
  data.insert(data.end(), {1, '1', 15});
  variable(data, 6);
  variable(data, 8);
  variable(data, 1);
  variable(data, childParent);
  put(data, 20, static_cast<std::uint32_t>(data.size()));
  data.insert(data.end(), {'I', 'D', 'X', 'T', 0, 56, 0, static_cast<std::uint8_t>(childOffset)});
  records.push_back(std::move(data));
  records.push_back({0x87, 'C', 'h', 'a', 'p', 't', 'e', 'r', 0x85, 'C', 'h', 'i', 'l', 'd'});

  Bytes result(original.begin(), original.begin() + 78);

  result.resize(78 + records.size() * 8 + 2);
  result[76] = 0;
  result[77] = static_cast<std::uint8_t>(records.size());

  for (std::size_t entry = 0; entry < records.size(); ++entry) {
    put(result, 78 + entry * 8, static_cast<std::uint32_t>(result.size()));
    result.insert(result.end(), records[entry].begin(), records[entry].end());
  }

  return result;
}

void reject(const Bytes &bytes, mobi::ErrorCode expected, mobi::Limits limits = {}) {
  try {
    (void)mobi::parse(bytes, limits);
  } catch (const mobi::Error &error) {
    require(error.code() == expected, "Unexpected parser error category");
    require(*error.what() != 0, "Parser error must own a diagnostic");

    return;
  }

  throw std::runtime_error("Malformed/limited book was accepted");
}

void checkOptionalFilepos(const Bytes &original) {
  auto records = unpack(original);
  std::string text = "<a filepos='4096'>valid link</a>"
                     "<a filepos='XXXXXXXXXX'><strong>readable label</strong></a>";

  text.resize(4096, ' ');
  text += "<p>valid target</p>";
  records[0][0] = 0;
  records[0][1] = 1;
  records[0][8] = 0;
  records[0][9] = 1;
  put(records[0], 4, static_cast<std::uint32_t>(text.size()));
  records[1] = Bytes(text.begin(), text.end());

  const auto book = mobi::parse(pack(original, records));
  const auto &html = book.sections.at(0).html;

  require(html.find("href=\"1.xhtml#mobi-filepos-4096\">valid link</a>") != std::string::npos &&
            html.find("<span id=\"mobi-filepos-4096\"></span><p>valid target</p>") != std::string::npos,
          "Public parse lost the independent valid position beside a malformed link");
  require(html.find("<strong>readable label</strong></a>") != std::string::npos &&
            html.find("filepos=") == std::string::npos && html.find("mobi-filepos-0") == std::string::npos,
          "Public parse lost readable malformed-link content or guessed a zero destination");
}
} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2, "Expected fixture directory argument");

    const auto directory = std::filesystem::path(argv[1]);
    const auto original = read(directory / "format-original.mobi");
    auto book = mobi::parse(original);

    checkOptionalFilepos(original);

    require(book.format == mobi::Format::MOBI6 && !book.hybrid, "Wrong original book family");
    require(book.metadata.title == "Original Reader fixture", "Original title mismatch");
    require(book.sections.size() == 1 && book.sections[0].id == "sections/1.xhtml",
            "Canonical section mismatch");
    require(book.sections[0].html.find("MOBI footnote source text.") != std::string::npos,
            "Lost original text");
    require(book.resources.size() == 1 && book.resources[0].id == "resources/1.png" &&
              book.resources[0].mediaType == "image/png",
            "Original image mismatch");
    require(book.resources[0].bytes.size() > 8 && book.resources[0].bytes[0] == 0x89, "Image bytes lost");

    auto borrowed = original;
    auto owned = mobi::parse(borrowed);

    std::fill(borrowed.begin(), borrowed.end(), 0);
    require(owned.sections[0].html == book.sections[0].html &&
              owned.resources[0].bytes == book.resources[0].bytes,
            "Result borrowed input bytes");

    const auto cp = mobi::parse(read(directory / "format-cp1252.mobi"));

    require(cp.sections[0].html.find("caf\xc3\xa9 \xe2\x82\xac") != std::string::npos,
            "CP1252 conversion mismatch");
    require(mobi::parse(read(directory / "format-palmdoc.mobi")).sections[0].html == book.sections[0].html,
            "PalmDOC fixture differs from original plaintext");
    require(mobi::parse(read(directory / "format-kf8.azw3")).format == mobi::Format::KF8,
            "Explicit flat-v8 compatibility fixture rejected");
    // Flat-v8 compatibility has one declared text flow. A multi-flow header
    // must use structural KF8 reconstruction and cannot bypass FDST validation.
    auto flatRecords = unpack(read(directory / "format-kf8.azw3"));
    const auto flatMainLength = get(flatRecords[0], 4);
    const auto flatHtml = mobi::parse(pack(original, flatRecords)).sections[0].html;
    const std::string flatTail = "<p>Auxiliary flat tail</p>";

    flatRecords[1].insert(flatRecords[1].end(), flatTail.begin(), flatTail.end());
    put(flatRecords[0], 196, 1);

    require(mobi::parse(pack(original, flatRecords)).sections[0].html == flatHtml,
            "Single-flow flat-v8 padding escaped its declared text length");
    put(flatRecords[0], 196, 2);
    reject(pack(original, flatRecords), mobi::ErrorCode::INVALID_DATA);

    Bytes flatFdst(28);

    std::copy_n("FDST", 4, flatFdst.begin());
    put(flatFdst, 4, 12);
    put(flatFdst, 8, 2);
    put(flatFdst, 16, flatMainLength);
    put(flatFdst, 20, flatMainLength);
    put(flatFdst, 24, flatMainLength + static_cast<std::uint32_t>(flatTail.size()));
    put(flatRecords[0], 192, static_cast<std::uint32_t>(flatRecords.size()));
    flatRecords.push_back(std::move(flatFdst));
    reject(pack(original, flatRecords), mobi::ErrorCode::INVALID_DATA);

    reject(read(directory / "format-drm.mobi"), mobi::ErrorCode::UNSUPPORTED_ENCRYPTION);
    reject(read(directory / "format-invalid.mobi"), mobi::ErrorCode::INVALID_DATA);

    // Every truncation before the resource record must be rejected, including record tables/header ends.
    const auto resourceOffset = get(original, 94);

    for (std::size_t end = 0; end < resourceOffset; ++end) {
      reject(Bytes(original.begin(), original.begin() + static_cast<std::ptrdiff_t>(end)),
             mobi::ErrorCode::INVALID_DATA);
    }

    auto changed = original;

    put(changed, 78, 1);
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, 86, get(changed, 78) - 1);
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, 94, static_cast<std::uint32_t>(changed.size() + 1));
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, get(changed, 78) + 20, 0xffffffff);
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, get(changed, 78) + 84, 0xffffffff);
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, get(changed, 78) + 128, 0x40);
    reject(changed, mobi::ErrorCode::INVALID_DATA);

    // A declared short header must not read DRM/extra-data fields from the appended title.
    changed = original;
    put(changed, get(changed, 78) + 20, 116);
    require(mobi::parse(changed).sections[0].html == book.sections[0].html,
            "Optional fields escaped declared header");

    auto records = unpack(original);

    exth(records[0], {{100, {'A', 'd', 'a'}},
                      {100, {'G', 'r', 'a', 'c', 'e'}},
                      {503, {'F', 'u', 'l', 'l'}},
                      {524, {'e', 'n', '-', 'G', 'B'}},
                      {113, {'u', 'r', 'n', ':', '1'}}});

    const auto metadata = mobi::parse(pack(original, records)).metadata;

    require(metadata.title == "Full" && metadata.authors == std::vector<std::string>{"Ada", "Grace"} &&
              metadata.language == "en-GB" && metadata.identifier == "urn:1",
            "EXTH metadata mismatch");
    changed = pack(original, records);
    put(changed, get(changed, 78) + 248 + 12 + 4, 7);
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    records = unpack(original);
    records.push_back(Bytes{'B', 'O', 'U', 'N', 'D', 'A', 'R', 'Y'});

    auto selected = unpack(read(directory / "format-kf8.azw3"));

    exth(records[0], {{121, {0, 0, 0, 4}}});
    records.insert(records.end(), selected.begin(), selected.end());

    const auto hybridBytes = pack(original, records);
    const auto hybrid = mobi::parse(hybridBytes);

    require(hybrid.hybrid && hybrid.format == mobi::Format::KF8 &&
              hybrid.sections[0].html.find("KF8 original") != std::string::npos &&
              hybrid.sections[0].html.find("../resources/1.png") != std::string::npos &&
              hybrid.resources.front().bytes == book.resources.front().bytes,
            "Hybrid selected header/text/global resources mismatch");
    changed = hybridBytes;
    changed[get(changed, 78 + 4 * 8) + 13] = 1;
    reject(changed, mobi::ErrorCode::UNSUPPORTED_ENCRYPTION);
    changed = hybridBytes;
    put(changed, get(changed, 78 + 4 * 8) + 252, 0); // One present structural pointer forbids flat fallback.
    reject(changed, mobi::ErrorCode::INVALID_DATA);
    records = unpack(original);
    exth(records[0], {{121, {0xff, 0xff, 0xff, 0xfe}}});
    reject(pack(original, records), mobi::ErrorCode::INVALID_DATA);

    // The public entry point must combine header selection, structural KF8
    // reconstruction and the shared legacy image pool, not only a flat v8 body.
    records = unpack(original);
    records.push_back(Bytes{'B', 'O', 'U', 'N', 'D', 'A', 'R', 'Y'});
    selected = unpack(read(directory / "independent-kf8.azw3"));
    exth(records[0], {{121, {0, 0, 0, 4}}});
    records.insert(records.end(), selected.begin(), selected.end());

    const auto structuralHybrid = mobi::parse(pack(original, records));

    require(structuralHybrid.hybrid && structuralHybrid.format == mobi::Format::KF8 &&
              structuralHybrid.sections.size() == 4 && structuralHybrid.navigation.size() == 2 &&
              structuralHybrid.sections[0].html.find("Alpha section marker.") != std::string::npos &&
              structuralHybrid.sections[2].html.find("Omega section marker.") != std::string::npos &&
              structuralHybrid.sections[0].html.find("../resources/1.png") != std::string::npos &&
              structuralHybrid.resources.front().bytes == book.resources.front().bytes &&
              structuralHybrid.sections[1].html.find("Note destination survives reconstruction.") !=
                std::string::npos,
            "Public structural hybrid lost selected sections, navigation or shared resources");

    // A multi-flow KF8 declaration measures the main text, while FDST also
    // addresses auxiliary bytes stored in the same decompressed text records.
    selected = unpack(read(directory / "independent-kf8.azw3"));

    const auto mainLength = get(selected[0], 4);
    const auto fdstRecord = get(selected[0], 192);
    const std::string auxiliary = "p { color: navy; }";

    selected[1].resize(mainLength);
    put(selected[0], 240, 0);
    selected[1].insert(selected[1].end(), auxiliary.begin(), auxiliary.end());
    put(selected[0], 196, 2);
    selected[fdstRecord].resize(28);
    put(selected[fdstRecord], 8, 2);
    put(selected[fdstRecord], 20, mainLength);
    put(selected[fdstRecord], 24, mainLength + static_cast<std::uint32_t>(auxiliary.size()));

    const auto multiFlow = mobi::parse(pack(original, selected));

    require(multiFlow.sections.size() == structuralHybrid.sections.size() &&
              multiFlow.sections[0].html.find("Alpha section marker.") != std::string::npos &&
              multiFlow.sections.back().html.find(auxiliary) == std::string::npos,
            "Auxiliary KF8 flow was truncated or became reading-order content");

    mobi::Limits flowLimits;

    flowLimits.maxExpandedBytes = mainLength;
    reject(pack(original, selected), mobi::ErrorCode::LIMIT_EXCEEDED, flowLimits);
    selected[1].pop_back();
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);
    selected[1].push_back('}');
    put(selected[fdstRecord], 20, mainLength - 1);
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);
    put(selected[fdstRecord], 20, mainLength + 1);
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);
    put(selected[fdstRecord], 20, mainLength);
    put(selected[fdstRecord], 24, mainLength - 1);
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);
    put(selected[fdstRecord], 24, mainLength + static_cast<std::uint32_t>(auxiliary.size()));
    put(selected[0], 192, 0xffffffff);
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);

    // KindleGen can leave packed first/last content words in the FDST slot
    // for a single flow. They are not a 32-bit relative record index.
    selected = unpack(read(directory / "independent-kf8.azw3"));
    put(selected[0], 192, 0x00010000 | static_cast<std::uint32_t>(selected.size() - 1));

    selected[1].resize(get(selected[0], 4));
    selected[1].insert(selected[1].end(), auxiliary.begin(), auxiliary.end());
    put(selected[0], 240, 0);

    const auto singleFlow = mobi::parse(pack(original, selected));

    require(singleFlow.sections.size() == 4 && singleFlow.navigation.size() == 2 &&
              singleFlow.sections.back().html.find(auxiliary) == std::string::npos,
            "Single-flow packed content range or declared text length was ignored");
    put(selected[0], 196, 2);
    reject(pack(original, selected), mobi::ErrorCode::INVALID_DATA);

    records = unpack(read(directory / "format-cp1252.mobi"));

    std::string cpNote = "<p>caf\xe9 \x80<a filepos='0000000000'>note</a></p><p id='n'>Note</p>";
    const auto notePosition = cpNote.find("<p id='n'>");
    const auto positionDigits = std::to_string(notePosition);

    cpNote.replace(cpNote.find("0000000000"), 10,
                   std::string(10 - positionDigits.size(), '0') + positionDigits);
    records[1] = Bytes(cpNote.begin(), cpNote.end());
    put(records[0], 4, static_cast<std::uint32_t>(cpNote.size()));

    const auto cpLinked = mobi::parse(pack(original, records)).sections[0].html;
    const auto cpTarget = "mobi-filepos-" + std::to_string(notePosition);

    require(cpLinked.find("caf\xc3\xa9 \xe2\x82\xac") != std::string::npos &&
              cpLinked.find("href=\"1.xhtml#" + cpTarget + "\"") != std::string::npos &&
              cpLinked.find("<span id=\"" + cpTarget + "\"></span><p id='n'>") != std::string::npos,
            "Public-parse CP1252 filepos moved after UTF8 expansion");

    records = unpack(original);

    std::string entityCollision = "<html><body><p id='&#109obi-filepos&#X2d;4096'>Authored target</p>"
                                  "<a href='#mobi-filepos-4096'>Authored link</a>"
                                  "<a filepos='4096'>Generated link</a>";

    entityCollision.resize(4096, ' ');
    entityCollision += "<p>Generated target</p></body></html>";
    records[1] = Bytes(entityCollision.begin(), entityCollision.end());
    put(records[0], 4, static_cast<std::uint32_t>(entityCollision.size()));

    const auto collisionHtml = mobi::parse(pack(original, records)).sections[0].html;

    require(collisionHtml.find("id='&#109obi-filepos&#X2d;4096'") != std::string::npos &&
              collisionHtml.find("href='#mobi-filepos-4096'") != std::string::npos &&
              collisionHtml.find("href=\"1.xhtml#mobi-filepos-4096-\"") != std::string::npos &&
              collisionHtml.find("<span id=\"mobi-filepos-4096-\"></span><p>Generated target</p>") !=
                std::string::npos,
            "Entity-equivalent authored ID aliased a generated filepos target");

    records = unpack(original);

    const std::string fullDocument =
      "<?xml version='1.0'?><html><head><title>Hidden metadata</title></head>"
      "<body><p>Visible chapter</p><a filepos='0'>First chapter</a></body></html>";

    records[1] = Bytes(fullDocument.begin(), fullDocument.end());
    put(records[0], 4, static_cast<std::uint32_t>(fullDocument.size()));

    const auto documentHtml = mobi::parse(pack(original, records)).sections[0].html;

    require(documentHtml.starts_with(
              "<?xml version='1.0'?><html><head><title>Hidden metadata</title></head><body>") &&
              documentHtml.find("<body><span id=\"mobi-filepos-0\"></span><p>Visible chapter</p>") !=
                std::string::npos,
            "Document-start anchor escaped body and changed head/title parsing");

    const auto withNcx = mobi::parse(ncxBook(original));

    require(withNcx.navigation.size() == 2 && withNcx.navigation[0].label == "Chapter" &&
              withNcx.navigation[0].depth == 0 && withNcx.navigation[1].label == "Child" &&
              withNcx.navigation[1].depth == 1 &&
              withNcx.navigation[1].target == "sections/1.xhtml#mobi-filepos-6",
            "Legacy authored NCX labels/ancestry/targets lost");
    require(withNcx.sections[0].html.find("id=\"mobi-filepos-6\"") != std::string::npos,
            "Legacy authored NCX anchor not injected");
    require(withNcx.resources.size() == 1, "CNCX index strings leaked into encoded resources");
    reject(ncxBook(original, 1), mobi::ErrorCode::INVALID_DATA);
    changed = original;
    put(changed, get(changed, 78) + 244, 10000);
    reject(changed, mobi::ErrorCode::INVALID_DATA);

    mobi::Limits limits;

    limits.maxInputBytes = original.size() - 1;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxExpandedBytes = 10;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxMetadataBytes = 1;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxRecords = 2;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxResourceBytes = 1;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxWorkUnits = 1;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxSections = 0;
    reject(original, mobi::ErrorCode::LIMIT_EXCEEDED, limits);

    std::cout << "core: original fixtures, ownership, truncations, header extents and limits passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "core: " << error.what() << '\n';

    return 1;
  }
}
