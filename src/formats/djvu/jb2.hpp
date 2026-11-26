// Copyright (c) 2026 ttldtor and Lev Matyushkin.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// JB2 algorithms adapted from djvu-jb2 0.46.0 (MIT), revision c8e86c93214f9f10093c2c696945cfef0c9e500d.

#pragma once

#include "codec.hpp"

namespace reader::djvu {
/** An owned dictionary symbol; packed rows run bottom to top, with black MSB-first pixels. */
struct Jb2Symbol {
  /** Symbol width in pixels, including an empty symbol's zero width. */
  std::int32_t width{};
  /** Symbol height in pixels. */
  std::int32_t height{};
  /** Byte-aligned packed rows, each (width + 7) / 8 bytes long. */
  Vector<std::uint8_t> packedBitmap;

  /** @param memory Resource that must outlive this symbol. */
  explicit Jb2Symbol(MemoryBudget *memory) : packedBitmap(memory) {
  }
};

/** Owns every symbol, including inherited symbols; no source views are retained. */
struct Jb2Dictionary {
  /** Symbols in stream reference order. */
  Vector<Jb2Symbol> symbols;

  /** @param memory Resource that must outlive the dictionary. */
  explicit Jb2Dictionary(MemoryBudget *memory) : symbols(memory) {
  }
};

/** Owned page mask and optional foreground-palette assignment. */
struct Jb2Image {
  /** Page width in pixels. */
  std::uint32_t width{};
  /** Page height in pixels. */
  std::uint32_t height{};
  /** Top-down, byte-aligned packed rows; black pixels are 1, MSB first. */
  Vector<std::uint8_t> packedBitmap;
  /** Top-down per-pixel blit index; -1 is background. Empty when indexing was not requested. */
  Vector<std::int32_t> blitIndex;
  /** Number of page blit records, including fully clipped and empty blits. */
  std::uint32_t blitCount{};

  /** @param memory Resource that must outlive the image. */
  explicit Jb2Image(MemoryBudget *memory) : packedBitmap(memory), blitIndex(memory) {
  }
};

/** Decode a Djbz stream. Throws ReaderError on invalid input, cancellation, or resource limits.
 * @param input Complete compressed chunk payload; never retained.
 * @param inherited Optional source dictionary; never retained or modified.
 * @param context Limits and allocation resource; must outlive the returned dictionary.
 * @return Independently owned dictionary, including all inherited symbols referenced by the stream.
 */
Jb2Dictionary decodeJb2Dictionary(Bytes input, const Jb2Dictionary *inherited, Context &context);

/** Decode an Sjbz page. Throws ReaderError on invalid input, cancellation, or resource limits.
 * @param input Complete compressed chunk payload; never retained.
 * @param shared Optional shared dictionary; never retained or modified.
 * @param context Limits and allocation resource; must outlive the returned image.
 * @param indexed Whether to retain a per-pixel blit index for FGbz palette assignment.
 * @return Owned top-down mask with black pixels set to 1.
 */
Jb2Image decodeJb2(Bytes input, const Jb2Dictionary *shared, Context &context, bool indexed = false);
} // namespace reader::djvu
