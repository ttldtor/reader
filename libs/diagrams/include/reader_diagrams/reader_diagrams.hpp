// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <expected>
#include <memory>
#include <portals/drawing.hpp>
#include <stop_token>
#include <string_view>

namespace reader_diagrams {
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
  std::size_t maxItems{128};                         ///< Maximum tokens or nodes.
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

/** @brief Validate syntax without allocating or checking glyphs or output geometry.
 * @param input Borrowed source, used only during the call.
 * @param maxInputBytes Maximum accepted source length in bytes.
 * @param maxItems Maximum token or node count.
 * @return Success or a syntax or configured-limit error.
 */
std::expected<void, Error> validateChain(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems);
/** @brief Validate the supported rooted-tree Mermaid flowchart subset without allocating.
 * @param input Borrowed Mermaid source, used only during the call.
 * @param maxInputBytes Maximum accepted source length in bytes.
 * @param maxItems Maximum distinct node count, from 2 to 128 inclusive.
 * @return Success or a syntax, unsupported-feature or configured-limit error.
 */
std::expected<void, Error> validateMermaid(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems);
/** @brief Lay out a supported Mermaid flowchart tree with owned output.
 * Visible glyph bounds are centered in both axes inside each padded rectangle.
 * Trees use layered geometry, then a compact indented layout if required to fit.
 * Multiple parents, cycles, disconnected nodes and conflicting labels are rejected.
 * @param input Borrowed Mermaid source, used only during the call.
 * @param font Owning font lease on the supplied budget root.
 * @param budget Root charged for transient layout and the returned scene.
 * @param options Positive bounds, font size and opaque colors.
 * @param stop Cooperative cancellation token.
 * @return Owned scene and extent, or a typed error with no partial result.
 */
std::expected<Prepared, Error> prepareMermaid(std::string_view input, const portals::drawing::Font &font,
                                              std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                              std::stop_token stop = {});
/** @brief Parse and lay out one supported block without performing I/O.
 * Visible glyph bounds use the same two-axis centering as Mermaid nodes.
 * @param input Borrowed UTF-8 source, retained only until this call returns.
 * @param font Owning font lease on the supplied budget root.
 * @param budget Root charged for transient layout and the returned scene.
 * @param options Positive bounds, font size and opaque colors.
 * @param stop Cooperative cancellation token.
 * @return Owned scene and extent, or a typed error with no partial result.
 */
std::expected<Prepared, Error> prepareChain(std::string_view input, const portals::drawing::Font &font,
                                            std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                            std::stop_token stop = {});
} // namespace reader_diagrams
