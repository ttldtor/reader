// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <portals/sixel.hpp>

namespace reader::detail {
/** @brief Configure the native Reader's matched writer and fixed RGB332 renderer.
 * @param writer Writer options receiving the exact renderer qualification on success.
 * @param pixels Negotiated maximum screen-origin extent.
 * @return Owning encoder or an unchanged writer and typed encoder failure.
 * Reader pages and decoded illustrations are opaque RGB24 (alpha is flattened before admission).
 * This encoder paints every final clip pixel, uses transparent band/prefix padding and a fixed
 * palette that cannot recolor retained neighboring pixels. Opaque updates therefore need no
 * preliminary cell erasure. This qualification does not promise atomic terminal presentation.
 */
inline std::expected<std::shared_ptr<portals::RasterRenderer>, portals::SceneWriterError>
configureReaderRaster(portals::SceneFrameWriterOptions &writer, portals::CanvasPixelSize pixels) {
  constexpr portals::RasterWriterProfile PROFILE{1, 1, true, true, true, true, true};
  auto renderer = portals::createSixelRenderer(PROFILE, {pixels});

  if (renderer)
    writer.profile = (*renderer)->profile();

  return renderer;
}
} // namespace reader::detail
