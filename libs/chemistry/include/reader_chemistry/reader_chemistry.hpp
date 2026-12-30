// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <optional>
#include <reader_math/reader_math.hpp>

/** @brief Bounded chemical typesetting and regular-ring preparation without I/O. */
namespace reader_chemistry {
using Error = reader_math::Error;       ///< Shared typed syntax, admission and drawing failures.
using Options = reader_math::Options;   ///< Source, node, pixel, font and palette bounds.
using Prepared = reader_math::Prepared; ///< Owning immutable scene and its measured extent.

/** @brief Supported edge multiplicities in a skeletal ring. */
enum class BondOrder {
  SINGLE,
  DOUBLE
};

/** @brief Owned six-carbon ring graph; edge i joins vertex i to (i + 1) modulo six. */
struct Ring {
  std::array<BondOrder, 6> bonds{};         ///< Clockwise edges; vertices are implicit carbon atoms.
  bool aromatic{};                          ///< Delocalized aromatic circle; all graph edges are single.
  std::optional<std::size_t> hydroxyVertex; ///< First OH attachment in source order, retained for compatibility.
  std::array<bool, 6> hydroxyVertices{};    ///< OH presence by vertex, clockwise from the top; each attaches once.
};

/** @brief Validate a compact chemical formula, excluding the enclosing ce command.
 * Supports real element symbols, positive integer subscripts and one terminal explicit charge.
 * Examples are H2O, SO4^2- and SO_{4}^{2-}. Groups, reactions and isotope notation are unsupported.
 * @param input Borrowed ASCII body, used only during the call; outer whitespace is allowed.
 * @param maxInputBytes Maximum original source bytes, from 1 to 4096 inclusive.
 * @param maxItems Maximum element groups plus an optional charge, from 1 to 128 inclusive.
 * @return Success, INVALID_INPUT, UNSUPPORTED or LIMIT; no allocation or I/O occurs.
 */
std::expected<void, Error> validateChemicalFormula(std::string_view input, std::size_t maxInputBytes,
                                                   std::size_t maxItems);

/** @brief Prepare upright chemical symbols using the existing measured mathematical script layout.
 * Translation inserts only index braces; its separate bounded temporary storage is charged to budget.
 * The original-source byte limit is checked before translation, not against the expanded notation.
 * @param input Borrowed chemical body without the enclosing ce command.
 * @param font Owning regular-face lease; retained by the completed scene.
 * @param budget Shared root charging temporary storage, font leases and scene storage.
 * @param options Original-input, element-group, output and font bounds with opaque palette colors.
 * @param stop Cooperative cancellation; no partial scene escapes on failure.
 * @return Owning scene or a typed syntax, resource, cancellation or drawing failure.
 */
std::expected<Prepared, Error> prepareChemicalFormula(std::string_view input, const portals::drawing::Font &font,
                                                      std::shared_ptr<portals::SourceBudget> budget,
                                                      Options options = {}, std::stop_token stop = {});

/** @brief Parse the bounded Chemfig ring subset into an owning graph without allocation.
 * Supports six-membered single/double-bond rings and single-bond aromatic rings, with at most one OH branch on each
 * vertex. A (-OH) branch after an edge attaches to its destination; before the first edge it attaches to vertex zero.
 * Whitespace between tokens is accepted. Other groups, duplicate/nested branches, angles and TeX commands are
 * unsupported.
 * @param input Borrowed body such as *6(-=-=-=) or **6(------).
 * @param maxInputBytes Maximum original source bytes, from 1 to 4096 inclusive.
 * @param maxItems Maximum vertices plus attached groups; 1 to 128 inclusive, six for a bare ring plus one per OH group.
 * @return Owned graph or a typed syntax/unsupported/configured-limit error.
 */
std::expected<Ring, Error> parseStructure(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems);

/** @brief Validate the supported structural notation without allocation or geometry checks.
 * @param input Borrowed Chemfig ring body.
 * @param maxInputBytes Original byte limit, from 1 to 4096 inclusive.
 * @param maxItems Maximum vertices plus attached groups, from 1 to 128 inclusive.
 * @return Success or a typed parsing/configured-limit error.
 */
std::expected<void, Error> validateStructure(std::string_view input, std::size_t maxInputBytes, std::size_t maxItems);

/** @brief Prepare a regular six-membered ring using native drawing primitives.
 * Double bonds use parallel inset strokes; aromatic notation uses a closed inscribed circle.
 * OH labels use measured upright glyphs, with the oxygen adjacent to the radial branch bond in every direction.
 * Font height defines the ring bond length. When a multi-OH drawing does not fit, external radial bonds may
 * shorten within a bounded set while ring size, font height, stroke and topology remain unchanged. Single-OH
 * drawings retain their normal bond length. Returns LIMIT if no admitted layout fits without collisions.
 * @param input Borrowed Chemfig body; no source is retained by the completed scene.
 * @param font Valid regular-face lease; retained by scenes containing a measured OH label.
 * @param budget Shared root charging all retained drawing commands.
 * @param options Source, vertex, geometry, font-size and palette bounds.
 * @param stop Cooperative cancellation, checked between bounded drawing operations.
 * @return Owning scene or a typed syntax, resource, cancellation or drawing failure.
 */
std::expected<Prepared, Error> prepareStructure(std::string_view input, const portals::drawing::Font &font,
                                                std::shared_ptr<portals::SourceBudget> budget, Options options = {},
                                                std::stop_token stop = {});
} // namespace reader_chemistry
