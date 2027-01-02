// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "jbig2.hpp"
#include "fax.hpp"
#include "jbig2_arithmetic.hpp"
#include "jbig2_huffman.hpp"

namespace reader_pdf::detail {
namespace jbig2 {
// Track decoded bitmap bytes independently of syntax nodes. Compressed image
// data must not consume the document parser's syntax allowance as pixel storage.
struct DecodeBudget : Budget {
  Budget &parent;
  std::size_t remaining;

  explicit DecodeBudget(Budget &source) : Budget(source), parent(source), remaining(limits.maxDecodedBytes) {
  }

  ~DecodeBudget() {
    parent.work = work;
    parent.nodes = nodes;
    parent.syntax = syntax;
  }

  void samples(std::size_t count) {
    if (count > remaining)
      fail(ErrorCode::LIMIT, "JBIG2 decoded bitmap budget exceeded");
    remaining -= count;
  }
};

class Input {
  std::span<const std::uint8_t> bytes_;
  std::size_t position_{};

public:
  explicit Input(std::span<const std::uint8_t> bytes) : bytes_(bytes) {
  }

  bool empty() const {
    return position_ == bytes_.size();
  }

  std::uint32_t integer(unsigned length) {
    const auto bytes = take(length);
    std::uint32_t value{};
    for (const auto byte : bytes) {
      value = (value << 8) | byte;
    }
    return value;
  }

  std::span<const std::uint8_t> take(std::size_t length) {
    if (length > bytes_.size() - position_) {
      fail(ErrorCode::INVALID, "Truncated JBIG2 segment");
    }
    auto result = bytes_.subspan(position_, length);
    position_ += length;
    return result;
  }

  std::span<const std::uint8_t> rest() {
    return take(bytes_.size() - position_);
  }
};

struct Bitmap {
  std::size_t width{}, height{};
  std::vector<std::uint8_t> pixels;

  Bitmap(std::size_t w, std::size_t h, DecodeBudget &budget, bool initialize = true) : width(w), height(h) {
    const auto count = byteCount(w, h, 1, budget.limits.maxDecodedBytes);
    budget.samples(count);
    if (initialize)
      pixels.resize(count);
  }

  unsigned pixel(std::int64_t x, std::int64_t y) const {
    return x >= 0 && y >= 0 && std::uint64_t(x) < width && std::uint64_t(y) < height
             ? pixels[std::size_t(y) * width + std::size_t(x)]
             : 0;
  }
};

// T.88 Figures 3-6, ordered left to right from the oldest row.
struct Offset {
  int x, y;
};

std::vector<Offset> templatePixels(unsigned pattern, std::span<const Offset> adaptive) {
  std::vector<Offset> result;
  if (pattern == 0) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {-2, -1}, {-1, -1}, {0, -1},
              {1, -1},  {2, -1}, {-4, 0}, {-3, 0},  {-2, 0},  {-1, 0}};
  } else if (pattern == 1) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {2, -2}, {-2, -1}, {-1, -1},
              {0, -1},  {1, -1}, {2, -1}, {-3, 0}, {-2, 0},  {-1, 0}};
  } else if (pattern == 2) {
    result = {{-1, -2}, {0, -2}, {1, -2}, {-2, -1}, {-1, -1}, {0, -1}, {1, -1}, {-2, 0}, {-1, 0}};
  } else {
    result = {{-3, -1}, {-2, -1}, {-1, -1}, {0, -1}, {1, -1}, {-4, 0}, {-3, 0}, {-2, 0}, {-1, 0}};
  }
  for (const auto offset : adaptive) {
    if (offset.y > 0 || (offset.y == 0 && offset.x >= 0)) {
      fail(ErrorCode::INVALID, "Noncausal JBIG2 adaptive template");
    }
    result.push_back(offset);
  }
  std::sort(result.begin(), result.end(), [](const auto a, const auto b) {
    return a.y < b.y || (a.y == b.y && a.x < b.x);
  });
  return result;
}

Bitmap mmr(std::span<const std::uint8_t>, std::size_t, std::size_t, DecodeBudget &);

Bitmap generic(Input &input, std::size_t width, std::size_t height, DecodeBudget &budget) {
  const auto flags = input.integer(1);
  if (flags & 0xf0) {
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 generic region flags");
  }
  if (flags & 1)
    return mmr(input.rest(), width, height, budget);
  const auto pattern = (flags >> 1) & 3;
  const bool predict = (flags & 8) != 0;
  std::array<Offset, 4> adaptive;
  const auto count = pattern == 0 ? 4u : 1u;
  for (unsigned n = 0; n < count; ++n) {
    adaptive[n] = {static_cast<std::int8_t>(input.integer(1)), static_cast<std::int8_t>(input.integer(1))};
  }
  const auto offsets = templatePixels(pattern, std::span(adaptive).first(count));
  budget.allocate(std::size_t{1} << offsets.size());
  std::vector<std::uint8_t> contexts(std::size_t{1} << offsets.size());
  Arithmetic arithmetic(input.rest(), budget);
  Bitmap image(width, height, budget);
  constexpr std::size_t TYPICAL[] = {0x9b25, 0x795, 0xe5, 0x195};
  bool typical{};
  for (std::size_t y = 0; y < height; ++y) {
    budget.charge(width);
    if (predict) {
      typical ^= arithmetic.bit(contexts[TYPICAL[pattern]]);
    }
    if (typical) {
      if (y) {
        std::copy_n(image.pixels.begin() + (y - 1) * width, width, image.pixels.begin() + y * width);
      }
      continue;
    }
    for (std::size_t x = 0; x < width; ++x) {
      std::size_t context{};
      for (const auto offset : offsets) {
        context = (context << 1) | image.pixel(std::int64_t(x) + offset.x, std::int64_t(y) + offset.y);
      }
      image.pixels[y * width + x] = arithmetic.bit(contexts[context]);
    }
  }
  return image;
}

void combine(Bitmap &page, const Bitmap &region, std::int64_t x, std::int64_t y, unsigned operation,
             DecodeBudget &budget) {
  if (operation > 4)
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 combination operator");
  const auto left = std::max<std::int64_t>(0, x), top = std::max<std::int64_t>(0, y);
  const auto right = std::min<std::int64_t>(page.width, x + static_cast<std::int64_t>(region.width));
  const auto bottom = std::min<std::int64_t>(page.height, y + static_cast<std::int64_t>(region.height));
  if (left >= right || top >= bottom)
    return;
  for (auto row = top; row < bottom; ++row) {
    budget.charge(static_cast<std::size_t>(right - left));
    for (auto col = left; col < right; ++col) {
      auto &target = page.pixels[std::size_t(row) * page.width + std::size_t(col)];
      const auto source = region.pixels[std::size_t(row - y) * region.width + std::size_t(col - x)];
      switch (operation) {
      case 0:
        target |= source;
        break;
      case 1:
        target &= source;
        break;
      case 2:
        target ^= source;
        break;
      case 3:
        target = static_cast<std::uint8_t>(!(target ^ source));
        break;
      case 4:
        target = source;
        break;
      }
    }
  }
}

struct Segment {
  std::uint32_t number{}, page{};
  unsigned type{};
  std::vector<std::uint32_t> references;
  std::span<const std::uint8_t> bytes;
};

Segment segment(Input &input, DecodeBudget &budget) {
  budget.value();
  Segment out;
  out.number = input.integer(4);
  const auto flags = input.integer(1);
  out.type = flags & 63;
  const auto refHeader = input.integer(1);
  auto refCount = refHeader >> 5;
  if (refCount == 7) {
    // The high five count bits were already consumed.
    refCount = ((refHeader & 31) << 24) | input.integer(3);
    refCount &= 0x1fffffff;
    if (refCount > budget.limits.maxObjects)
      fail(ErrorCode::LIMIT, "JBIG2 reference count exceeds limit");
    input.take((std::size_t(refCount) + 8) / 8);
  } else if (refCount > 4) {
    fail(ErrorCode::INVALID, "Invalid JBIG2 reference count");
  }
  if (refCount > budget.limits.maxObjects) {
    fail(ErrorCode::LIMIT, "JBIG2 reference limit exceeded");
  }
  budget.allocate(std::size_t(refCount) * sizeof(std::uint32_t));
  out.references.reserve(refCount);
  for (unsigned i = 0; i < refCount; ++i) {
    out.references.push_back(input.integer(out.number <= 256 ? 1 : out.number <= 65536 ? 2 : 4));
  }
  out.page = input.integer(flags & 64 ? 4 : 1);
  const auto length = input.integer(4);
  if (length == 0xffffffff) {
    fail(ErrorCode::UNSUPPORTED, "Unbounded JBIG2 segment length");
  }
  out.bytes = input.take(length);
  return out;
}

using Symbols = std::vector<std::shared_ptr<const Bitmap>>;

struct Resource {
  Symbols symbols;
  std::optional<Huffman> table;
};

using Resources = std::map<std::uint32_t, Resource>;

Huffman codeTable(Input &data, DecodeBudget &budget) {
  const auto flags = data.integer(1);
  if (flags & 128)
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 table flags");
  const auto prefixBits = ((flags >> 1) & 7) + 1, rangeBits = ((flags >> 4) & 7) + 1;
  auto low = static_cast<std::int32_t>(data.integer(4));
  const auto high = static_cast<std::int32_t>(data.integer(4));
  if (high <= low)
    fail(ErrorCode::INVALID, "Invalid JBIG2 Huffman range");
  Bits bits(data.rest(), budget);
  std::vector<HuffmanRow> rows;
  auto current = std::int64_t(low);
  while (current < high) {
    budget.value();
    budget.allocate(sizeof(HuffmanRow));
    const auto length = bits.read(prefixBits), range = bits.read(rangeBits);
    if (range > 32)
      fail(ErrorCode::INVALID, "Invalid JBIG2 custom range length");
    rows.push_back({length, range, current, 0});
    current += std::int64_t{1} << range;
  }
  rows.push_back({bits.read(prefixBits), 32, std::int64_t(low) - 1, 1});
  rows.push_back({bits.read(prefixBits), 32, high, 0});
  if (flags & 1)
    rows.push_back({bits.read(prefixBits), 0, 0, 2});
  return Huffman(rows, budget);
}

struct Imports {
  Symbols symbols;
  std::vector<const Huffman *> tables;
  std::size_t next{};

  Imports(const Segment &item, const Resources &resources, DecodeBudget &budget) {
    for (const auto id : item.references) {
      const auto found = resources.find(id);
      if (found == resources.end())
        fail(ErrorCode::INVALID, "Missing JBIG2 referenced segment");
      const auto &resource = found->second;
      // Keep every imported prefix within the same object limit before
      // growth, so later subtraction from that limit remains well defined.
      if (resource.symbols.size() > budget.limits.maxObjects - symbols.size()) {
        fail(ErrorCode::LIMIT, "JBIG2 imported symbol count exceeds limit");
      }
      budget.allocate(resource.symbols.size() * sizeof(Symbols::value_type));
      symbols.insert(symbols.end(), resource.symbols.begin(), resource.symbols.end());
      if (resource.table) {
        budget.allocate(2 * sizeof(const Huffman *));
        tables.push_back(&*resource.table);
      }
    }
  }

  Huffman choose(unsigned choice, std::span<const unsigned> builtins, DecodeBudget &budget) {
    if (choice == 3) {
      if (next >= tables.size())
        fail(ErrorCode::INVALID, "Missing JBIG2 custom table");
      return tables[next++]->copy(budget);
    }
    if (choice >= builtins.size() || builtins[choice] == 0)
      fail(ErrorCode::INVALID, "Invalid JBIG2 Huffman selection");
    return standard(builtins[choice], budget);
  }
};

Bitmap mmr(std::span<const std::uint8_t> bytes, std::size_t width, std::size_t height, DecodeBudget &budget) {
  FaxOptions options;
  options.k = -1;
  options.endOfBlock = false;
  options.blackIs1 = true;
  Bitmap result(width, height, budget, false);
  result.pixels = decodeFax(bytes, width, height, options, budget);
  for (std::size_t y = 0; y < height; ++y) {
    budget.charge(width);
    for (std::size_t x = 0; x < width; ++x) {
      auto &pixel = result.pixels[y * width + x];
      pixel = pixel ? 1 : 0;
    }
  }
  return result;
}

Resource dictionary(Input &data, const Segment &item, const Resources &resources, DecodeBudget &budget) {
  const auto flags = data.integer(2);
  if ((flags & 3) != 1 || (flags & 0xff80))
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 symbol dictionary coding");
  const auto exported = data.integer(4), added = data.integer(4);
  if (added > budget.limits.maxObjects || exported > budget.limits.maxObjects)
    fail(ErrorCode::LIMIT, "JBIG2 symbol limit exceeded");
  Imports imports(item, resources, budget);
  const unsigned dhTables[] = {4, 5, 0}, dwTables[] = {2, 3, 0}, sizeTables[] = {1};
  const auto dh = imports.choose((flags >> 2) & 3, dhTables, budget);
  const auto dw = imports.choose((flags >> 4) & 3, dwTables, budget);
  const auto sizeTable = imports.choose((flags & 64) ? 3 : 0, sizeTables, budget);
  const auto exportTable = standard(1, budget);
  Bits bits(data.rest(), budget);
  auto symbols = std::move(imports.symbols);
  const auto old = symbols.size();
  if (added > budget.limits.maxObjects - old || exported > old + added)
    fail(ErrorCode::LIMIT, "JBIG2 symbol count exceeded");
  budget.allocate(added * sizeof(Symbols::value_type));
  symbols.reserve(old + added);
  std::int64_t height{};
  while (symbols.size() < old + added) {
    budget.charge();
    height += dh.value(bits);
    if (height <= 0 || std::uint64_t(height) > budget.limits.maxDecodedBytes)
      fail(ErrorCode::INVALID, "Invalid JBIG2 symbol height");
    std::int64_t width{};
    std::size_t total{};
    std::vector<std::size_t> widths;
    for (;;) {
      budget.charge();
      const auto delta = dw.decode(bits);
      if (!delta)
        break;
      width += *delta;
      if (width <= 0 || std::uint64_t(width) > budget.limits.maxDecodedBytes - total ||
          widths.size() >= old + added - symbols.size())
        fail(ErrorCode::INVALID, "Invalid JBIG2 symbol width");
      total += static_cast<std::size_t>(width);
      budget.allocate(sizeof(std::size_t));
      widths.push_back(static_cast<std::size_t>(width));
    }
    if (widths.empty())
      fail(ErrorCode::INVALID, "Empty JBIG2 symbol height class");
    const auto encoded = sizeTable.value(bits);
    if (encoded < 0)
      fail(ErrorCode::INVALID, "Invalid JBIG2 class byte count");
    Bitmap collective(total, static_cast<std::size_t>(height), budget);
    if (encoded == 0) {
      const auto stride = (total + 7) / 8;
      const auto packed = bits.take(byteCount(stride, collective.height, 1, budget.limits.maxDecodedBytes));
      for (std::size_t y = 0; y < collective.height; ++y) {
        budget.charge(total);
        for (std::size_t x = 0; x < total; ++x)
          collective.pixels[y * total + x] = (packed[y * stride + x / 8] >> (7 - x % 8)) & 1;
      }
    } else {
      auto packed = bits.take(static_cast<std::size_t>(encoded));
      collective = mmr(packed, total, collective.height, budget);
    }
    std::size_t column{};
    for (const auto w : widths) {
      budget.allocate(sizeof(Bitmap) + 64);
      auto symbol = std::make_shared<Bitmap>(w, collective.height, budget);
      for (std::size_t y = 0; y < collective.height; ++y) {
        budget.charge(w);
        std::copy_n(collective.pixels.begin() + y * total + column, w, symbol->pixels.begin() + y * w);
      }
      symbols.push_back(std::move(symbol));
      column += w;
    }
  }
  Resource result;
  std::size_t index{};
  bool use{};
  while (index < symbols.size()) {
    budget.charge();
    const auto count = exportTable.value(bits);
    if (count < 0 || std::uint64_t(count) > symbols.size() - index)
      fail(ErrorCode::INVALID, "Invalid JBIG2 symbol export range");
    if (use) {
      if (std::size_t(count) > exported - result.symbols.size())
        fail(ErrorCode::INVALID, "Too many JBIG2 exported symbols");
      budget.allocate(std::size_t(count) * sizeof(Symbols::value_type));
      result.symbols.insert(result.symbols.end(), symbols.begin() + index, symbols.begin() + index + count);
    }
    index += static_cast<std::size_t>(count);
    use = !use;
  }
  if (result.symbols.size() != exported)
    fail(ErrorCode::INVALID, "Inconsistent JBIG2 exported symbol count");
  return result;
}

Huffman symbolCodes(Bits &bits, std::size_t count, DecodeBudget &budget) {
  std::array<HuffmanRow, 35> runRows{};
  for (unsigned n = 0; n < runRows.size(); ++n)
    runRows[n] = {bits.read(4), 0, n, 0};
  Huffman runs(runRows, budget);
  std::vector<HuffmanRow> rows;
  budget.allocate(count * sizeof(HuffmanRow));
  rows.reserve(count);
  while (rows.size() < count) {
    const auto code = runs.value(bits);
    unsigned length{}, repeat = 1;
    if (code < 32)
      length = static_cast<unsigned>(code);
    else if (code == 32) {
      if (rows.empty())
        fail(ErrorCode::INVALID, "JBIG2 length repeat without previous value");
      length = rows.back().length;
      repeat = 3 + bits.read(2);
    } else if (code == 33)
      repeat = 3 + bits.read(3);
    else if (code == 34)
      repeat = 11 + bits.read(7);
    else
      fail(ErrorCode::INVALID, "Invalid JBIG2 length run");
    if (repeat > count - rows.size())
      fail(ErrorCode::INVALID, "JBIG2 symbol length run exceeds count");
    while (repeat--)
      rows.push_back({length, 0, static_cast<std::int64_t>(rows.size()), 0});
  }
  bits.align();
  return Huffman(rows, budget);
}

Bitmap text(Input &data, std::size_t width, std::size_t height, const Segment &item, const Resources &resources,
            DecodeBudget &budget) {
  const auto flags = data.integer(2);
  if (!(flags & 1) || (flags & 0x8002))
    fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 text coding");
  const auto huffman = data.integer(2);
  if (huffman & 0xffc0)
    fail(ErrorCode::UNSUPPORTED, "JBIG2 text refinement tables are unsupported");
  const auto count = data.integer(4);
  if (count > budget.limits.maxObjects)
    fail(ErrorCode::LIMIT, "JBIG2 symbol instance limit exceeded");
  Imports imports(item, resources, budget);
  const unsigned fsTables[] = {6, 7, 0}, dsTables[] = {8, 9, 10}, dtTables[] = {11, 12, 13};
  const auto fs = imports.choose(huffman & 3, fsTables, budget);
  const auto ds = imports.choose((huffman >> 2) & 3, dsTables, budget);
  const auto dt = imports.choose((huffman >> 4) & 3, dtTables, budget);
  Bits bits(data.rest(), budget);
  const auto ids = symbolCodes(bits, imports.symbols.size(), budget);
  Bitmap image(width, height, budget);
  if (flags & 512)
    std::fill(image.pixels.begin(), image.pixels.end(), std::uint8_t{1});
  const auto logStrips = (flags >> 2) & 3;
  const auto strips = std::int64_t{1} << logStrips;
  const auto corner = (flags >> 4) & 3, op = (flags >> 7) & 3;
  const bool transposed = (flags & 64) != 0;
  auto offset = std::int64_t((flags >> 10) & 31);
  if (offset >= 16)
    offset -= 32;
  std::int64_t strip = -dt.value(bits) * strips, first{};
  std::size_t done{};
  while (done < count) {
    budget.charge();
    strip += dt.value(bits) * strips;
    first += fs.value(bits);
    auto s = first;
    for (;;) {
      budget.charge();
      if (done >= count)
        fail(ErrorCode::INVALID, "Too many JBIG2 text instances");
      const auto t = strip + bits.read(logStrips);
      const auto id = ids.value(bits);
      if (id < 0 || std::uint64_t(id) >= imports.symbols.size())
        fail(ErrorCode::INVALID, "Invalid JBIG2 symbol id");
      const auto &symbol = *imports.symbols[static_cast<std::size_t>(id)];
      const bool right = corner >= 2, bottom = (corner & 1) == 0;
      if ((!transposed && right) || (transposed && bottom))
        s += static_cast<std::int64_t>(transposed ? symbol.height : symbol.width) - 1;
      auto x = transposed ? t : s, y = transposed ? s : t;
      if (right)
        x -= static_cast<std::int64_t>(symbol.width) - 1;
      if (bottom)
        y -= static_cast<std::int64_t>(symbol.height) - 1;
      combine(image, symbol, x, y, op, budget);
      if ((!transposed && !right) || (transposed && !bottom))
        s += static_cast<std::int64_t>(transposed ? symbol.height : symbol.width) - 1;
      ++done;
      const auto delta = ds.decode(bits);
      if (!delta)
        break;
      s += *delta + offset;
    }
  }
  return image;
}

void segments(Input &input, Bitmap &image, bool globals, Resources &resources, DecodeBudget &budget) {
  bool pageSeen{};
  unsigned defaultOperator{};
  bool overrideOperator{};
  std::uint32_t pageNumber{};
  while (!input.empty()) {
    const auto item = segment(input, budget);
    if (resources.contains(item.number))
      fail(ErrorCode::INVALID, "Duplicate JBIG2 resource number");
    budget.allocate(sizeof(Resource) + 80);
    Input data(item.bytes);
    switch (item.type) {
    case 0:
      resources.emplace(item.number, dictionary(data, item, resources, budget));
      break;
    case 53:
      resources.emplace(item.number, Resource{{}, codeTable(data, budget)});
      break;
    case 48: {
      if (globals || pageSeen) {
        fail(ErrorCode::INVALID, "Repeated JBIG2 page information");
      }
      pageSeen = true;
      pageNumber = item.page;
      if (!pageNumber)
        fail(ErrorCode::INVALID, "JBIG2 page association is zero");
      const auto w = data.integer(4), h = data.integer(4);
      if (w != image.width || h != image.height) {
        fail(ErrorCode::INVALID, "JBIG2 image dimensions differ from PDF");
      }
      data.take(8);
      const auto flags = data.integer(1);
      defaultOperator = (flags >> 3) & 3;
      overrideOperator = (flags & 64) != 0;
      data.take(2);
      if (flags & 4) {
        std::fill(image.pixels.begin(), image.pixels.end(), std::uint8_t{1});
      }
      break;
    }
    case 6:
    case 7:
    case 38:
    case 39: {
      if (globals || !pageSeen || item.page != pageNumber) {
        fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 generic region references");
      }
      const auto w = data.integer(4), h = data.integer(4), x = data.integer(4), y = data.integer(4),
                 flags = data.integer(1);
      auto region =
        (item.type == 6 || item.type == 7) ? text(data, w, h, item, resources, budget) : generic(data, w, h, budget);
      combine(image, region, x, y, overrideOperator ? (flags & 7) : defaultOperator, budget);
      break;
    }
    case 49:
    case 50:
    case 51:
    case 52:
      break;
    case 62:
      if (data.integer(4) & 0x80000000u)
        fail(ErrorCode::UNSUPPORTED, "Required JBIG2 extension is unsupported");
      break;
    default:
      fail(ErrorCode::UNSUPPORTED, "Unsupported JBIG2 segment type");
    }
  }
  if (!globals && !pageSeen) {
    fail(ErrorCode::INVALID, "Missing JBIG2 page information");
  }
}
} // namespace jbig2

std::vector<std::uint8_t> decodeJbig2(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> globals,
                                      std::size_t width, std::size_t height, Budget &parent) {
  cancelled(parent.stop);
  jbig2::DecodeBudget budget(parent);
  jbig2::Bitmap image(width, height, budget);
  jbig2::Input globalInput(globals), input(bytes);
  jbig2::Resources resources;
  jbig2::segments(globalInput, image, true, resources, budget);
  jbig2::segments(input, image, false, resources, budget);
  for (std::size_t y = 0; y < height; ++y) {
    budget.charge(width);
    for (std::size_t x = 0; x < width; ++x) {
      auto &v = image.pixels[y * width + x];
      v = v ? 0 : 255;
    }
  }
  return std::move(image.pixels);
}
} // namespace reader_pdf::detail
