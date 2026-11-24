#include "../src/detail.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string_view>

namespace {
using mobi::detail::Bytes;
using mobi::detail::Context;
using mobi::detail::Draft;
using mobi::detail::IndexData;

void require(bool condition, std::string_view message) {
  if (!condition) {
    throw std::runtime_error(std::string(message));
  }
}

void put16(Bytes &bytes, std::size_t offset, std::uint16_t value) {
  bytes.at(offset) = static_cast<std::uint8_t>(value >> 8);
  bytes.at(offset + 1) = static_cast<std::uint8_t>(value);
}

void put32(Bytes &bytes, std::size_t offset, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) {
    bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (24 - 8 * i));
  }
}

void append(Bytes &bytes, std::string_view value) { bytes.insert(bytes.end(), value.begin(), value.end()); }

void variable(Bytes &bytes, std::uint32_t value) {
  std::uint8_t groups[5]{};
  std::size_t count{};

  do {
    groups[count++] = static_cast<std::uint8_t>(value & 0x7f);
    value >>= 7;
  } while (value != 0);

  while (count != 0) {
    --count;
    bytes.push_back(groups[count] | (count == 0 ? 0x80 : 0));
  }
}

Bytes entry(std::string_view name, std::uint8_t control, std::initializer_list<std::uint32_t> values) {
  Bytes bytes{static_cast<std::uint8_t>(name.size())};

  append(bytes, name);
  bytes.push_back(control);

  for (const auto value : values) {
    variable(bytes, value);
  }

  return bytes;
}

Bytes indexHeader(std::initializer_list<std::uint8_t> tags, unsigned cncx = 0) {
  Bytes bytes(56);

  std::copy_n("INDX", 4, bytes.begin());
  put32(bytes, 4, 56);
  put32(bytes, 24, 1);
  put32(bytes, 28, 65001);
  put32(bytes, 52, cncx);
  append(bytes, "TAGX");
  bytes.resize(68);
  put32(bytes, 60, static_cast<std::uint32_t>(12 + tags.size()));
  put32(bytes, 64, 1);
  bytes.insert(bytes.end(), tags);

  return bytes;
}

Bytes indexEntries(const std::vector<Bytes> &entries) {
  Bytes bytes(56);
  std::vector<std::uint16_t> offsets;

  std::copy_n("INDX", 4, bytes.begin());
  put32(bytes, 4, 56);
  put32(bytes, 24, static_cast<std::uint32_t>(entries.size()));

  for (const auto &value : entries) {
    offsets.push_back(static_cast<std::uint16_t>(bytes.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
  }

  put32(bytes, 20, static_cast<std::uint32_t>(bytes.size()));
  append(bytes, "IDXT");

  for (const auto offset : offsets) {
    bytes.push_back(static_cast<std::uint8_t>(offset >> 8));
    bytes.push_back(static_cast<std::uint8_t>(offset));
  }

  return bytes;
}

Bytes strings(std::initializer_list<std::string_view> values) {
  Bytes result;

  for (const auto value : values) {
    variable(result, static_cast<std::uint32_t>(value.size()));
    append(result, value);
  }

  return result;
}

// These are original binary fixtures. Expected prose and ordering are authored
// below and do not depend on a second invocation of the implementation.
struct Fixture {
  std::vector<Bytes> records;
  Bytes input;
  Bytes text;
  std::vector<mobi::detail::RecordRange> ranges;

  void pack() {
    input.clear();
    ranges.clear();

    for (const auto &record : records) {
      ranges.push_back({input.size(), record.size()});
      input.insert(input.end(), record.begin(), record.end());
    }
  }

  Context context(mobi::Limits limits = {}) const {
    Context result(input, limits);

    result.records = ranges;
    result.header = result.absoluteRecord(0);
    result.version = 8;
    result.text = text;

    return result;
  }
};

constexpr std::string_view SKELETON = "<html><body></body></html>";
const std::string FRAGMENT_A = "<p aid='a'>\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82</p>";
const std::string FRAGMENT_B = "<p aid='b'>Two</p><a href='kindle:pos:fid:0002:off:000000000H'>Go</a>"
                               "<a href='kindle:pos:fid:0000:off:000000000B'>Back</a>"
                               "<a href='kindle:pos:fid:0002:off:0000000003'>Tag</a>";
const std::string FRAGMENT_C = "<p aid='c'>\xE4\xB8\x96\xE7\x95\x8C"
                               "X</p>";

Fixture makeFixture() {
  Fixture fixture;

  fixture.records.resize(12);
  fixture.records[0].resize(264, 0xff);
  put32(fixture.records[0], 192, 8);
  put32(fixture.records[0], 196, 1);
  put32(fixture.records[0], 244, 5);
  put32(fixture.records[0], 248, 3);
  put32(fixture.records[0], 252, 1);
  put32(fixture.records[0], 260, 9);

  const auto secondSource =
    static_cast<std::uint32_t>(SKELETON.size() + FRAGMENT_A.size() + FRAGMENT_B.size());

  fixture.records[1] = indexHeader({1, 1, 3, 0, 6, 2, 12, 0, 0, 0, 0, 1});
  fixture.records[2] =
    indexEntries({entry("0", 5, {2, 0, static_cast<std::uint32_t>(SKELETON.size())}),
                  entry("1", 5, {1, secondSource, static_cast<std::uint32_t>(SKELETON.size())})});
  fixture.records[3] = indexHeader({4, 1, 3, 0, 6, 2, 12, 0, 0, 0, 0, 1});
  fixture.records[4] = indexEntries(
    {entry("12", 5, {0, 0, static_cast<std::uint32_t>(FRAGMENT_A.size())}),
     entry("12", 5,
           {1, static_cast<std::uint32_t>(FRAGMENT_A.size()), static_cast<std::uint32_t>(FRAGMENT_B.size())}),
     entry(std::to_string(secondSource + 12), 5, {2, 0, static_cast<std::uint32_t>(FRAGMENT_C.size())})});
  fixture.records[5] = indexHeader({3, 1, 3, 0, 4, 1, 12, 0, 6, 2, 48, 0, 21, 1, 192, 0, 0, 0, 0, 1}, 1);
  fixture.records[6] = indexEntries({entry("0", 0x15, {0, 0, 0, 11}), entry("1", 0x55, {12, 1, 2, 17, 0})});
  fixture.records[7] = strings({"Chapter one", "Child \xE4\xB8\x96\xE7\x95\x8C"});
  fixture.records[9] = indexHeader({1, 1, 3, 0, 6, 1, 12, 0, 0, 0, 0, 1}, 1);
  fixture.records[10] = indexEntries({entry("text", 5, {0, 2})});
  fixture.records[11] = strings({"Start reading"});

  append(fixture.text, SKELETON);
  append(fixture.text, FRAGMENT_A);
  append(fixture.text, FRAGMENT_B);
  append(fixture.text, SKELETON);
  append(fixture.text, FRAGMENT_C);
  fixture.records[8].resize(20);
  std::copy_n("FDST", 4, fixture.records[8].begin());
  put32(fixture.records[8], 4, 12);
  put32(fixture.records[8], 8, 1);
  put32(fixture.records[8], 16, static_cast<std::uint32_t>(fixture.text.size()));
  fixture.pack();

  return fixture;
}

void rejects(Fixture fixture, const std::function<void(Context &)> &operation,
             mobi::ErrorCode expected = mobi::ErrorCode::INVALID_DATA, mobi::Limits limits = {}) {
  fixture.pack();
  auto context = fixture.context(limits);

  try {
    operation(context);
  } catch (const mobi::Error &error) {
    require(error.code() == expected, "Wrong parser error category");

    return;
  }

  throw std::runtime_error("Malformed or excessive fixture was accepted");
}

void checkReconstruction() {
  const auto fixture = makeFixture();
  auto context = fixture.context();
  const auto draft = mobi::detail::readKf8(context);
  const auto content = [](const mobi::detail::RawSection &section) {
    return std::string(section.bytes.begin(), section.bytes.end());
  };

  require(draft.sections.size() == 2, "Wrong reading-order section count");
  require(draft.sections[0].id == "sections/1.xhtml" && draft.sections[1].id == "sections/2.xhtml",
          "Unstable section IDs");
  require(content(draft.sections[0]) == "<html><body>" + FRAGMENT_B + FRAGMENT_A + "</body></html>",
          "Fragments were not inserted into the current skeleton in table order");
  require(content(draft.sections[1]) == "<html><body>" + FRAGMENT_C + "</body></html>",
          "Second section is not reconstructed");
  require(draft.links.size() == 3, "Missing KF8 position rewrites");
  require(draft.links[0].to == "2.xhtml#kf8-f2-o17", "Position rewrite target is not section-relative");
  require(draft.links[1].to == "1.xhtml#kf8-f0-o11", "Earlier fragment link target changed");

  const auto anchor = [](const mobi::detail::RawSection &section, std::string_view id) {
    const auto found = std::find_if(section.anchors.begin(), section.anchors.end(),
                                    [&](const auto &value) { return value.id == id; });

    require(found != section.anchors.end(), "Missing raw anchor");

    return found->offset;
  };

  require(anchor(draft.sections[0], "kf8-f0-o11") == 23 + FRAGMENT_B.size(),
          "Later insertion did not shift earlier fragment anchor");
  require(anchor(draft.sections[1], "kf8-f2-o17") == 29,
          "UTF8 target was counted as characters instead of bytes");
  require(anchor(draft.sections[1], "kf8-f2-o3") == 15,
          "Within-tag Draft position must remain exact for finalizer snapping");
  require(draft.navigation.size() == 3, "Authored NCX or guide was dropped");
  require(draft.navigation[0].label == "Chapter one" && draft.navigation[0].depth == 0,
          "Wrong root navigation");
  require(draft.navigation[1].label == "Child \xE4\xB8\x96\xE7\x95\x8C" && draft.navigation[1].depth == 1,
          "Nested authored navigation was flattened");
  require(draft.navigation[1].target == "sections/2.xhtml#kf8-f2-o17", "Navigation target is not canonical");
  require(draft.navigation[2].label == "Start reading" &&
            draft.navigation[2].target == "sections/2.xhtml#kf8-f2-o0",
          "Guide position was not preserved");
}

void checkFlowLayout() {
  auto fixture = makeFixture();

  put32(fixture.records[0], 192, 0x0001000b);
  fixture.pack();

  auto context = fixture.context();

  require(mobi::detail::readKf8(context).sections.size() == 2,
          "Packed single-flow content range was used as an FDST record index");

  const auto read = [](Context &value) { mobi::detail::readKf8(value); };

  put32(fixture.records[0], 196, 2);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[0], 196, 2);
  rejects(fixture, read); // A declared multi-flow FDST must contain both ranges.
  fixture = makeFixture();
  put32(fixture.records[0], 196, 2);
  put32(fixture.records[0], 192, mobi::detail::NO_RECORD);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[0], 196, mobi::detail::NO_RECORD);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[0], 192, 0x00010000);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[0], 192, 0x000100ff);
  rejects(fixture, read); // Packed last-content record must exist.
}

void checkIndexes() {
  auto fixture = makeFixture();
  auto context = fixture.context();
  const auto index = mobi::detail::readIndex(context, 5);

  require(index.entries.size() == 2 && index.strings.at(12) == "Child \xE4\xB8\x96\xE7\x95\x8C",
          "CNCX string addressing is wrong");
  require(index.entries[1].tags.at(6) == std::vector<std::uint32_t>({2, 17}), "INDX tag values changed");
  require(!index.entries[0].tags.contains(21), "Masked-out optional tags must be absent");

  // The mask's all-ones code announces a byte length, consumed before values.
  fixture.records[1] = indexHeader({7, 1, 3, 0, 8, 1, 12, 0, 0, 0, 0, 1});
  fixture.records[2] = indexEntries({entry("x", 7, {3, 129, 2, 9})});
  fixture.pack();
  context = fixture.context();

  const auto extended = mobi::detail::readIndex(context, 1);

  require(extended.entries[0].tags.at(7) == std::vector<std::uint32_t>({129, 2}),
          "TAGX byte-count form is wrong");
  require(extended.entries[0].tags.at(8) == std::vector<std::uint32_t>({9}),
          "TAGX byte count consumed next tag");

  // CNCX keys restart in 64-KiB address windows for successive records.
  fixture.records[1] = indexHeader({7, 1, 1, 0, 0, 0, 0, 1}, 2);
  fixture.records[2] = indexEntries({entry("x", 1, {7})});
  fixture.records[3] = strings({"first"});
  fixture.records[4] = strings({"second"});
  fixture.pack();
  context = fixture.context();

  const auto windows = mobi::detail::readIndex(context, 1);

  require(windows.strings.at(0) == "first" && windows.strings.at(65536) == "second",
          "CNCX record base is wrong");
}

void checkRawNavigationAndOpaqueText() {
  auto fixture = makeFixture();
  const auto secondSource =
    static_cast<std::uint32_t>(SKELETON.size() + FRAGMENT_A.size() + FRAGMENT_B.size());

  fixture.records[5] = indexHeader({1, 1, 1, 0, 3, 1, 2, 0, 4, 1, 4, 0, 0, 0, 0, 1}, 1);
  fixture.records[6] =
    indexEntries({entry("0", 7, {0, 0, 0}), entry("1", 7, {secondSource + 26 + 17, 12, 1})});
  fixture.records[7].resize((fixture.records[7].size() + 3) & ~std::size_t(3), 0);
  fixture.pack();

  auto context = fixture.context();
  const auto draft = mobi::detail::readKf8(context);

  require(draft.navigation[0].target == "sections/1.xhtml#kf8-s0-o0",
          "Raw skeleton navigation was not mapped");
  require(draft.navigation[1].target == "sections/2.xhtml#kf8-f2-o17",
          "Raw fragment navigation was not mapped");
  require(draft.navigation[1].depth == 1, "Heading-only navigation depth changed");

  fixture = makeFixture();

  const std::string opaque =
    R"(<!-- <a href='kindle:pos:invalid'> --><script>var x="<a href='kindle:pos:invalid'>";</script><![CDATA[<a href='kindle:pos:invalid'><a href='kindle:pos:invalid'>]]>)"
    R"(<textarea><a href='kindle:pos:fid:FFFF:off:0000'></textarea><TITLE><a href='kindle:pos:invalid'></TITLE>)"
    R"(<xmp><a href='kindle:pos:invalid'></xmp><iframe><a href='kindle:pos:invalid'></iframe>)"
    R"(<noembed><a href='kindle:pos:invalid'></noembed><noframes><a href='kindle:pos:invalid'></noframes>)"
    R"(<plaintext><a href='kindle:pos:invalid'>)";

  // Put opaque markup in a separate zero-fragment skeleton section. It must
  // never be interpreted as an authored position link.
  const auto extraSource = static_cast<std::uint32_t>(fixture.text.size());

  fixture.records[2] =
    indexEntries({entry("0", 5, {2, 0, 26}), entry("1", 5, {1, secondSource, 26}),
                  entry("2", 5, {0, extraSource, static_cast<std::uint32_t>(opaque.size())})});
  append(fixture.text, opaque);
  put32(fixture.records[8], 16, static_cast<std::uint32_t>(fixture.text.size()));
  fixture.pack();
  context = fixture.context();

  require(mobi::detail::readKf8(context).links.size() == 3, "Opaque markup produced position rewrites");
}

void checkNavigationEntitiesAndExtensions() {
  auto fixture = makeFixture();
  const auto secondSource =
    static_cast<std::uint32_t>(SKELETON.size() + FRAGMENT_A.size() + FRAGMENT_B.size());

  // Fully present repeated groups are accepted; unused extension values are
  // consumed inside the entry bounds before reconstruction selects its prefix.
  fixture.records[2] = indexEntries(
    {entry("0", 0x0a, {2, 2, 0, 26, 0, 26}), entry("1", 0x0a, {1, 1, secondSource, 26, secondSource, 26})});
  fixture.records[7] = strings({"First &amp; Second &#x754C; &unknown; &#0;", "Child"});
  fixture.records[6] = indexEntries({entry("0", 0x15, {0, 0, 0, 11})});
  fixture.pack();

  auto context = fixture.context();
  const auto draft = mobi::detail::readKf8(context);

  require(draft.sections.size() == 2, "Bounded SKEL extension groups were rejected");
  require(draft.navigation[0].label == "First & Second \xE7\x95\x8C &unknown; \xEF\xBF\xBD",
          "Navigation labels did not decode common/numeric entities consistently");

  fixture.records[7] = strings({"&lt;&gt;&quot;&apos;&nbsp; &#55296; &#1114112; &#xZZ;", "Child"});
  fixture.pack();
  context = fixture.context();

  require(mobi::detail::readKf8(context).navigation[0].label ==
            "<>\"'\xC2\xA0 \xEF\xBF\xBD \xEF\xBF\xBD &#xZZ;",
          "Invalid scalar or unknown entity handling changed");
}

void checkMalformedIndexes() {
  const auto read = [](Context &context) { mobi::detail::readIndex(context, 1); };
  auto fixture = makeFixture();

  fixture.records[1].resize(60);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[1], 60, 0xffffffff);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[1], 60, 13);
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[1][70] = 0;
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[1][70] = 5;
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[1], 64, 0);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[1], 24, 0xffffffff);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[2], 20, 0xfffffffe);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[2], 24, 0xffffffff);
  rejects(fixture, read);
  fixture = makeFixture();

  const auto idxt = mobi::detail::u32(fixture.records[2], 20);

  put16(fixture.records[2], idxt + 6, 56);
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[2] = indexEntries({Bytes{1, 'x', 5, 0}});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[2] = indexEntries({Bytes{1, 'x', 5, 0x7f, 0x7f, 0x7f, 0x7f, 0xff}});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[1] = indexHeader({7, 1, 3, 0, 0, 0, 0, 1});
  fixture.records[2] = indexEntries({entry("x", 3, {2, 1})});
  rejects(fixture, read);

  const auto readNcx = [](Context &context) { mobi::detail::readIndex(context, 5); };

  fixture = makeFixture();
  fixture.records[7] = {0};
  rejects(fixture, readNcx);
  fixture.records[7] = {0xff};
  rejects(fixture, readNcx);
  fixture.records[7].resize(65537);
  rejects(fixture, readNcx);
  fixture = makeFixture();
  put32(fixture.records[5], 52, 0xffffffff);
  rejects(fixture, readNcx);
}

void checkMalformedKf8() {
  const auto read = [](Context &context) { mobi::detail::readKf8(context); };
  auto fixture = makeFixture();

  put32(fixture.records[0], 252, mobi::detail::NO_RECORD);
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[8].resize(10);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[8], 8, 0xffffffff);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[8], 12, 1);
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[8], 16, static_cast<std::uint32_t>(fixture.text.size() + 1));
  rejects(fixture, read);
  fixture = makeFixture();
  put32(fixture.records[8], 16, 26);
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[4] = indexEntries({entry("11", 5, {0, 0, 1})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[2] = indexEntries({entry("0", 5, {3, 0, 26})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[4] =
    indexEntries({entry("99999999", 5, {0, 0, 1}), entry("12", 5, {1, 1, 1}), entry("0", 5, {2, 0, 1})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[4] =
    indexEntries({entry("not-a-number", 5, {0, 0, 1}), entry("12", 5, {1, 1, 1}), entry("0", 5, {2, 0, 1})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[4] =
    indexEntries({entry("12", 5, {0, 0, 1}), entry("12", 5, {0, 1, 1}), entry("0", 5, {2, 0, 1})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[6] =
    indexEntries({entry("0", 0x55, {0, 0, 0, 11, 1}), entry("1", 0x55, {12, 1, 2, 17, 0})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[6] = indexEntries({entry("0", 0x15, {0, 0, 999, 0})});
  rejects(fixture, read);
  fixture = makeFixture();
  fixture.records[6] = indexEntries({entry("0", 0x15, {0, 0, 2, 12})});
  rejects(fixture, read); // Byte 12 is a continuation byte inside the first CJK character.
  fixture = makeFixture();
  fixture.records[6] = indexEntries({entry("0", 0x15, {999, 0, 0, 11})});
  rejects(fixture, read);
}

void checkLimitsAndBases() {
  const auto read = [](Context &context) { mobi::detail::readKf8(context); };
  mobi::Limits limits;

  limits.maxSections = 1;
  rejects(makeFixture(), read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
  limits = {};
  limits.maxExpandedBytes = 1;
  rejects(makeFixture(), read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
  limits = {};
  limits.maxIndexEntries = 1;
  rejects(makeFixture(), read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
  limits = {};
  limits.maxMetadataBytes = 1;
  rejects(makeFixture(), read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
  limits = {};
  limits.maxWorkUnits = 1;
  rejects(makeFixture(), read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);

  auto fixture = makeFixture();

  fixture.records[6] = indexEntries({entry("0", 0x15, {0, 0, 0, 11}), entry("1", 0x55, {12, 1, 2, 17, 0}),
                                     entry("2", 0x55, {12, 2, 2, 0, 1})});
  limits = {};
  limits.maxRecursionDepth = 1;
  rejects(fixture, read, mobi::ErrorCode::LIMIT_EXCEEDED, limits);
  fixture = makeFixture();

  fixture.records.insert(fixture.records.begin(),
                         {Bytes{'o', 'l', 'd'}, Bytes{'B', 'O', 'U', 'N', 'D', 'A', 'R', 'Y'}});
  fixture.pack();

  auto context = fixture.context();

  context.baseRecord = 2;
  context.header = context.record(0);

  const auto draft = mobi::detail::readKf8(context);

  require(draft.sections.size() == 2 && draft.navigation.size() == 3,
          "Indexes did not honor hybrid record base");
}
void checkIndependentCorpus(const std::filesystem::path &directory) {
  std::ifstream stream(directory / "independent-kf8.azw3", std::ios::binary);

  require(stream.good(), "Independent KF8 corpus could not be opened");

  const Bytes bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  const auto book = mobi::parse(bytes);

  require(book.format == mobi::Format::KF8 && !book.hybrid, "Wrong independent corpus family");
  require(book.metadata.title == "Original independent KF8 corpus", "Independent corpus title changed");
  require(book.sections.size() == 4, "Independent writer section count changed");
  require(book.sections[0].html.find("Alpha section marker.") != std::string::npos,
          "First independent section missing");
  require(book.sections[1].html.find("Note destination survives reconstruction.") != std::string::npos,
          "Second independent section missing");
  require(book.sections[2].html.find("Omega section marker.") != std::string::npos,
          "Third independent section missing");
  require(book.sections[3].html.find("Final independent fragment marker.") != std::string::npos,
          "Fourth independent section missing");
  require(book.resources.size() == 1 && book.resources[0].mediaType == "image/jpeg",
          "Independent JPEG resource missing");
  require(book.sections[0].html.find("../" + book.resources[0].id) != std::string::npos,
          "Independent image reference was not normalized");
  require(book.navigation.size() >= 2 && book.navigation[0].label == "First authored chapter" &&
            book.navigation[1].label == "Second authored chapter",
          "Authored independent navigation missing");
  require(book.navigation[0].target.starts_with("sections/1.xhtml#") &&
            book.navigation[1].target.starts_with("sections/3.xhtml#"),
          "Independent navigation targets changed");
  require(book.sections[0].html.find("2.xhtml#kf8-f1-o") != std::string::npos,
          "Independent byte-position link was not rewritten");
  require(book.sections[1].html.find("</a>Note destination") != std::string::npos ||
            book.sections[1].html.find("</span>Note destination") != std::string::npos,
          "Independent UTF8 byte-position anchor did not precede the intended text");

  std::ifstream malformedStream(directory / "malformed-writer-skel.azw3", std::ios::binary);

  require(malformedStream.good(), "Original malformed writer fixture could not be opened");

  const Bytes malformed{std::istreambuf_iterator<char>(malformedStream), std::istreambuf_iterator<char>()};
  bool rejected = false;

  try {
    mobi::parse(malformed);
  } catch (const mobi::Error &error) {
    require(error.code() == mobi::ErrorCode::INVALID_DATA, "Wrong malformed writer error category");
    rejected = true;
  }

  require(rejected, "Truncated SKEL values from original writer were accepted");
}
} // namespace

int main(int argc, char **argv) {
  try {
    checkFlowLayout();
    checkReconstruction();
    checkIndexes();
    checkRawNavigationAndOpaqueText();
    checkNavigationEntitiesAndExtensions();
    checkMalformedIndexes();
    checkMalformedKf8();
    checkLimitsAndBases();

    if (argc > 1) {
      checkIndependentCorpus(argv[1]);
    }
    std::cout << "KF8 index/reconstruction checks passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
