// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <expected>
#include <memory>
#include <portals/drawing.hpp>
#include <stop_token>
#include <string_view>

/** @brief Bounded native formula parsing and baseline-aware mathematical layout. */
namespace reader_math {
/** @brief Preparation failed without publishing a partial scene. */
enum class Error {
  INVALID_INPUT,  ///< Malformed source.
  UNSUPPORTED,    ///< Unsupported command or missing glyph.
  LIMIT,          ///< Input or output exceeds a fixed configured limit.
  WOULD_BLOCK,    ///< Shared budget temporarily lacks capacity.
  NO_MEMORY,      ///< Allocation failed.
  CANCELLED,      ///< Cooperative cancellation was requested.
  DRAWING_FAILURE ///< A drawing operation rejected its inputs or capacity.
};

/** @brief Layout and admission limits for a single block. */
struct Options {
  std::size_t maxInputBytes{4096};                   ///< Maximum source bytes.
  std::size_t maxItems{128};                         ///< Maximum syntax nodes, including rows and script containers.
  int maxWidth{1200};                                ///< Maximum output width in pixels.
  int maxHeight{4096};                               ///< Maximum output height in pixels.
  double fontHeight{24};                             ///< Main text ascent-to-descent height in pixels.
  portals::drawing::Color foreground{216, 222, 233}; ///< Opaque text and line color.
  portals::drawing::Color fill{46, 52, 64};          ///< Opaque node background.
};

/** @brief Immutable owned graphic; its scene retains copied text, fonts and credits. */
struct Prepared {
  portals::drawing::Scene scene; ///< Owned drawing commands.
  portals::RasterExtent extent;  ///< Required output dimensions in pixels.
  double baseline{};             ///< Main baseline from the top in pixels, zero for diagrams.
};

/** @brief Validate the bounded formula grammar without allocating or checking glyphs or geometry.
 * Supports ASCII atoms, groups, fractions, square roots, rectangular matrices, indices, prescripts, integral bounds,
 * thin spaces, pi and infinity. Whitespace is ignored. Nesting is capped at 32. Only prescript index arguments may be
 * empty; bases, other groups and duplicate right indices are invalid. Matrix cells must be nonempty and rows
 * rectangular; matrix, pmatrix and bmatrix environments use ampersands and double backslashes as separators.
 * @param input Borrowed source, used only during the call.
 * @param maxInputBytes Maximum accepted source length in bytes.
 * @param maxItems Maximum syntax nodes, including row and script containers; at most 4096.
 * @return Success or a syntax or configured-limit error.
 */
std::expected<void, Error> validateFormula(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems);
/** @brief Parse and lay out one supported block without performing I/O.
 * @param input Borrowed UTF-8 source, retained only until this call returns.
 * @param font Owning font lease on the supplied budget root.
 * @param budget Root charged for transient layout and the returned scene.
 * @param options Positive bounds, font size and opaque colors; the syntax depth is capped at 32.
 * @param stop Cooperative cancellation token.
 * @return Owned scene and extent, or a typed error with no partial result.
 */
std::expected<Prepared, Error> prepareFormula(std::string_view input, const portals::drawing::Font &font,
                                              std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                              std::stop_token stop = {});
} // namespace reader_math
