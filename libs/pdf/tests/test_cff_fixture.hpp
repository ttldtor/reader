// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace reader_pdf::test {
using CffData = std::vector<std::uint8_t>;

inline void cffAppend(CffData &to, const CffData &from) {
  to.insert(to.end(), from.begin(), from.end());
}

inline CffData cffIndex(const std::vector<CffData> &items) {
  CffData data{std::uint8_t(items.size() >> 8), std::uint8_t(items.size())};
  if (items.empty()) {
    return data;
  }

  data.push_back(4);
  std::size_t offset = 1;
  for (std::size_t i = 0; i <= items.size(); ++i) {
    for (int shift : {24, 16, 8, 0}) {
      data.push_back(std::uint8_t(offset >> shift));
    }

    if (i < items.size()) {
      offset += items[i].size();
    }
  }

  for (const auto &item : items) {
    cffAppend(data, item);
  }

  return data;
}

inline void cffInt(CffData &dict, int value) {
  dict.push_back(29);
  for (int shift : {24, 16, 8, 0}) {
    dict.push_back(std::uint8_t(std::uint32_t(value) >> shift));
  }
}

inline void type2Int(CffData &program, int value) {
  program.insert(program.end(), {28, std::uint8_t(unsigned(value) >> 8), std::uint8_t(value)});
}

inline CffData type2(const std::vector<int> &args, unsigned op) {
  CffData result;
  for (auto arg : args) {
    type2Int(result, arg);
  }

  if (op >= 1200) {
    result.push_back(12);
    op -= 1200;
  }

  result.push_back(std::uint8_t(op));

  return result;
}

inline CffData cffBox() {
  auto p = type2({10, 0}, 21);
  cffAppend(p, type2({200, 0, 0, 700, -200, 0}, 5));
  p.push_back(14);

  return p;
}

inline CffData cffCurve() {
  auto p = type2({0, 0}, 21);
  cffAppend(p, type2({0, 400, 400, 0, 0, -400}, 8));
  p.push_back(14);

  return p;
}

// The original fixture has a box A, curved B and an empty .notdef. All numeric
// offsets use fixed-width DICT operands, so the two assembly passes are stable.
inline CffData makeCff(bool cid = false, std::vector<CffData> glyphs = {{14}, cffBox(), cffCurve()},
                       const std::vector<CffData> &localSubrs = {}, const std::vector<CffData> &globalSubrs = {}) {
  const auto names = cffIndex({{'T', 'e', 's', 't'}});
  const auto strings = cffIndex({});
  const auto globals = cffIndex(globalSubrs);
  const auto chars = cffIndex(glyphs);
  CffData priv;
  cffInt(priv, 600);
  priv.push_back(20);
  cffInt(priv, 0);
  priv.push_back(21);
  if (!localSubrs.empty()) {
    cffInt(priv, 18);
    priv.push_back(19);
  }

  CffData charset{0};
  for (std::size_t i = 1; i < glyphs.size(); ++i) {
    const auto sid = cid ? 499 + i : 33 + i;
    charset.insert(charset.end(), {std::uint8_t(sid >> 8), std::uint8_t(sid)});
  }

  CffData encoding{0, std::uint8_t(glyphs.size() - 1)};
  for (std::size_t i = 1; i < glyphs.size(); ++i) {
    encoding.push_back(std::uint8_t(64 + i));
  }

  CffData selected{0};
  selected.resize(glyphs.size() + 1, 0);
  const auto subrs = cffIndex(localSubrs);
  CffData top, fdArray;
  std::size_t base{};
  for (int pass = 0; pass < 3; ++pass) {
    const auto charsetAt = base;
    const auto encodingAt = charsetAt + charset.size();
    const auto charsAt = encodingAt + encoding.size();
    const auto privAt = charsAt + chars.size();
    const auto fdAt = privAt + priv.size() + subrs.size();
    const auto selectedAt = fdAt + fdArray.size();
    top.clear();
    cffInt(top, int(charsetAt));
    top.push_back(15);
    cffInt(top, int(encodingAt));
    top.push_back(16);
    cffInt(top, int(charsAt));
    top.push_back(17);
    if (cid) {
      cffInt(top, 0);
      cffInt(top, 0);
      cffInt(top, 0);
      top.insert(top.end(), {12, 30});
      cffInt(top, int(fdAt));
      top.insert(top.end(), {12, 36});
      cffInt(top, int(selectedAt));
      top.insert(top.end(), {12, 37});
      CffData fd;
      cffInt(fd, int(priv.size()));
      cffInt(fd, int(privAt));
      fd.push_back(18);
      fdArray = cffIndex({fd});
    } else {
      cffInt(top, int(priv.size()));
      cffInt(top, int(privAt));
      top.push_back(18);
    }

    base = 4 + names.size() + cffIndex({top}).size() + strings.size() + globals.size();
  }

  CffData result{1, 0, 4, 4};
  for (const auto &section :
       {names, cffIndex({top}), strings, globals, charset, encoding, chars, priv, subrs, fdArray, selected}) {
    cffAppend(result, section);
  }

  return result;
}
} // namespace reader_pdf::test
