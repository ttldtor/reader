#include <mobi/book.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void put(Bytes &bytes, std::size_t offset, std::uint32_t value, unsigned width = 4) {
  for (unsigned index = 0; index < width; ++index) {
    bytes.at(offset + index) = static_cast<std::uint8_t>(value >> ((width - index - 1) * 8));
  }
}

Bytes ascii(std::string_view value) { return {value.begin(), value.end()}; }

Bytes container(Bytes text, std::size_t length, unsigned compression, std::vector<Bytes> extra = {},
                unsigned trailing = 0) {
  Bytes header(248);

  put(header, 0, compression, 2);
  put(header, 4, static_cast<std::uint32_t>(length));
  put(header, 8, 1, 2);
  put(header, 10, 4096, 2);
  std::copy_n("MOBI", 4, header.begin() + 16);
  put(header, 20, 232);
  put(header, 24, 2);
  put(header, 28, 65001);
  put(header, 36, 6);
  put(header, 108, 0xffffffff);
  put(header, 112, 2);
  put(header, 116, static_cast<std::uint32_t>(extra.size()));
  put(header, 240, trailing);
  put(header, 244, 0xffffffff);

  std::vector<Bytes> records{std::move(header), std::move(text)};

  for (auto &record : extra) {
    records.push_back(std::move(record));
  }

  Bytes bytes(78 + records.size() * 8 + 2);

  std::copy_n("BOOKMOBI", 8, bytes.begin() + 60);
  put(bytes, 76, static_cast<std::uint32_t>(records.size()), 2);

  for (std::size_t index = 0; index < records.size(); ++index) {
    put(bytes, 78 + index * 8, static_cast<std::uint32_t>(bytes.size()));
    bytes.insert(bytes.end(), records[index].begin(), records[index].end());
  }

  return bytes;
}

void reject(const Bytes &bytes, mobi::ErrorCode code = mobi::ErrorCode::INVALID_DATA,
            mobi::Limits limits = {}) {
  try {
    (void)mobi::parse(bytes, limits);
  } catch (const mobi::Error &error) {
    require(error.code() == code, "Wrong decompressor error category");

    return;
  }

  throw std::runtime_error("Malformed compressed book was accepted");
}

std::vector<Bytes> dictionary(std::vector<std::pair<Bytes, bool>> values) {
  Bytes huff(24 + 256 * 4 + 32 * 8);

  std::copy_n("HUFF", 4, huff.begin());
  put(huff, 4, 24);
  put(huff, 8, 24);
  put(huff, 12, 24 + 256 * 4);

  for (std::size_t index = 0; index < 256; ++index) {
    put(huff, 24 + index * 4, (static_cast<std::uint32_t>(values.size() - 1) << 8) | 0x88);
  }

  Bytes cdic(16 + values.size() * 2);

  std::copy_n("CDIC", 4, cdic.begin());
  put(cdic, 4, 16);
  put(cdic, 8, static_cast<std::uint32_t>(values.size()));
  put(cdic, 12, 8);

  for (std::size_t index = 0; index < values.size(); ++index) {
    put(cdic, 16 + index * 2, static_cast<std::uint32_t>(cdic.size() - 16), 2);
    const auto size = cdic.size();

    cdic.resize(size + 2);
    put(cdic, size,
        static_cast<std::uint32_t>(values[index].first.size()) | (values[index].second ? 0x8000 : 0), 2);
    cdic.insert(cdic.end(), values[index].first.begin(), values[index].first.end());
  }

  return {std::move(huff), std::move(cdic)};
}
} // namespace

int main() {
  try {
    // The back-reference copies from newly emitted bytes (distance 1, length 6).
    require(mobi::parse(container({'x', 0x80, 0x0b}, 7, 2)).sections[0].html == "xxxxxxx",
            "PalmDOC overlap copy mismatch");
    require(mobi::parse(container({3, 0x41, 0x42, 0x43, 0xc1, 0}, 6, 2)).sections[0].html ==
              std::string("ABC A\0", 6),
            "PalmDOC literals/space pair mismatch");
    reject(container({0x80, 0}, 3, 2));
    reject(container({'x', 0x80, 0x10}, 4, 2));
    reject(container({0x80}, 3, 2));
    reject(container({3, 'a'}, 3, 2));
    reject(container({'a'}, 2, 1));
    reject(container({'a'}, 1, 42), mobi::ErrorCode::UNSUPPORTED_FORMAT);
    require(mobi::parse(container({'a', 'b'}, 1, 1)).sections[0].html == "a",
            "Legacy plain record padding escaped its declared text length");
    require(mobi::parse(container({'a', 'b'}, 1, 2)).sections[0].html == "a",
            "Legacy PalmDOC padding escaped its declared text length");

    require(mobi::parse(container({'a', 'b', 0x82}, 1, 1, {}, 2)).sections[0].html == "a",
            "Trailing entry removal mismatch");
    require(mobi::parse(container({'a', 0}, 1, 1, {}, 1)).sections[0].html == "a",
            "Multibyte overlap removal mismatch");
    reject(container({'a', 0}, 1, 1, {}, 2));
    reject(container({0x84}, 1, 1, {}, 2));
    reject(container({3}, 1, 1, {}, 1));
    reject(container({'a', 0x80, 1}, 1, 1, {}, 2));

    const std::string expected = "<p>HUFF phrase</p>";
    auto records = dictionary({{ascii(expected), true}});

    require(mobi::parse(container({0}, expected.size(), 17480, records)).sections[0].html == expected,
            "Literal HUFF phrase mismatch");
    // A 32-bit secondary code exercises the shift-by-zero boundary.
    records = dictionary({{ascii(expected), true}});

    for (std::size_t index = 0; index < 256; ++index) {
      put(records[0], 24 + index * 4, 1);
    }

    for (std::size_t length = 1; length < 32; ++length) {
      put(records[0], 24 + 256 * 4 + (length - 1) * 8, 1);
    }

    require(mobi::parse(container({0, 0, 0, 0}, expected.size(), 17480, records)).sections[0].html ==
              expected,
            "HUFF 32-bit secondary code mismatch");
    put(records[0], 24 + 256 * 4 + 31 * 8, 1);
    reject(container({0, 0, 0, 0}, expected.size(), 17480, records));

    records = dictionary({{{0}, false}, {ascii(expected), true}});
    require(mobi::parse(container({1}, expected.size(), 17480, records)).sections[0].html == expected,
            "Recursive HUFF phrase mismatch");
    records = dictionary({{{0}, false}});
    reject(container({0}, 1, 17480, records));
    records = dictionary({{{0}, false}, {{1}, false}});
    reject(container({1}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    reject(container({1}, 1, 17480, records));
    put(records[0], 8, 0xffffffff);
    reject(container({0}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    put(records[0], 4, 0xffffffff);
    reject(container({0}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    put(records[0], 8, 0);
    reject(container({0}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    put(records[0], 24, 0x80); // Found prefix with zero length must not loop forever.
    reject(container({0}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    put(records[1], 12, 32); // A shift by 32 must be rejected before dictionary sizing.
    reject(container({0}, 1, 17480, records));
    records = dictionary({{ascii(expected), true}});
    put(records[1], 16, 0xffff, 2);
    reject(container({0}, 1, 17480, records));

    mobi::Limits limits;

    limits.maxIndexEntries = 1;
    reject(
      container({1}, expected.size(), 17480, dictionary({{ascii(expected), true}, {ascii(expected), true}})),
      mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxExpandedBytes = 100;
    require(mobi::parse(container({0}, expected.size(), 17480, dictionary({{ascii(expected), true}})), limits)
                .sections[0]
                .html == expected,
            "HUFF expansion limit must permit one valid phrase through finalization");
    // The short declaration passes preflight. Repeated codes must exhaust the
    // decoder budget before loadText truncates the result to that declaration.
    reject(container(Bytes(8, 0), expected.size(), 17480, dictionary({{ascii(expected), true}})),
           mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxRecursionDepth = 1;
    reject(container({2}, expected.size(), 17480,
                     dictionary({{{1}, false}, {{0}, false}, {ascii(expected), true}})),
           mobi::ErrorCode::LIMIT_EXCEEDED, limits);
    limits = {};
    limits.maxWorkUnits = 300;
    reject(container({0}, expected.size(), 17480, dictionary({{ascii(expected), true}})),
           mobi::ErrorCode::LIMIT_EXCEEDED, limits);

    std::cout << "compression: plain/PalmDOC/HUFF, overlap, dictionary cycles and bounds passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "compression: " << error.what() << '\n';

    return 1;
  }
}
