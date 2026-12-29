// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <portals/raster.hpp>
#include <portals/source_budget.hpp>
#include <reader/portals_document.hpp>
#include <stop_token>
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
#  include <portals/drawing.hpp>
#endif

#if READER_ENABLE_NATIVE_PLOTS && READER_ENABLE_NATIVE_MATH
#  include <reader_plot_math/reader_plot_math.hpp>
#  include <variant>
#endif

namespace reader::detail {
/** @brief Worker-safe holder of the bounded lazy bundled faces, charged to the document root. */
struct NativeGraphics {
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
  std::mutex mutex;
  std::array<std::optional<portals::drawing::Font>, 3> fonts;
#endif
};

#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
#  if READER_ENABLE_NATIVE_PLOTS && READER_ENABLE_NATIVE_MATH
using NativeScene = std::variant<portals::drawing::Scene, reader_plot_math::Scene>;
#  else
using NativeScene = portals::drawing::Scene;
#  endif
/** @brief Owning drawing/composed scene and the required pixel extent. */
struct NativePrepared {
  NativeScene scene;            ///< Immutable owning commands or plot/formula composition.
  portals::RasterExtent extent; ///< Positive width and height in output pixels.
};

/** @brief Prepare a supported block without rasterizing it.
 * @param state Per-document lazy font owner. @param paragraph Canonical immutable paragraph.
 * @param format Document format. @param presentation Revision-owned layout settings.
 * @param budget Shared source admission root. @param stop Cooperative cancellation.
 * @return Owning scene, fallback, or retryable error.
 */
std::expected<std::optional<NativePrepared>, portals::SourceError>
prepareNativeGraphic(NativeGraphics &state, const Paragraph &paragraph, BookFormat format,
                     const PortalsDocumentPresentation &presentation,
                     const std::shared_ptr<portals::SourceBudget> &budget, std::stop_token stop);
/** @brief Rasterize the admitted scene in the document's output domain.
 * @param prepared Owning scene borrowed until this synchronous call returns.
 * @param presentation Revision-owned opaque background colors.
 * @param raster Output domain on the same aggregate root as the scene.
 * @param stop Cooperative cancellation token.
 * @return Immutable image or a typed failure; resource rejection never changes the block kind.
 */
std::expected<portals::RasterImage, portals::SourceError>
rasterNativeGraphic(const NativePrepared &prepared, const PortalsDocumentPresentation &presentation,
                    const std::shared_ptr<portals::RasterContext> &raster, std::stop_token stop);
#endif
} // namespace reader::detail
