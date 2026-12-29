// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "native_graphics.hpp"
#if READER_ENABLE_NATIVE_CHEMISTRY
#  include <reader_chemistry/reader_chemistry.hpp>
#endif
#if READER_ENABLE_NATIVE_MATH
#  include <reader_math/reader_math.hpp>
#endif
#if READER_ENABLE_NATIVE_DIAGRAMS
#  include <reader_diagrams/reader_diagrams.hpp>
#endif
#if READER_ENABLE_NATIVE_PLOTS
#  include <reader_plots/reader_plots.hpp>
#endif
#include <algorithm>
#include <array>
#include <string_view>
#include <type_traits>

namespace reader::detail {
using portals::SourceError;

namespace {
constexpr std::size_t MAX_GRAPHIC_INPUT_BYTES = 4096;
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
template <class Error> std::optional<SourceError> retryError(Error error) {
  if (error == Error::WOULD_BLOCK)
    return SourceError::WOULD_BLOCK;
  if (error == Error::NO_MEMORY)
    return SourceError::NO_MEMORY;
  if (error == Error::CANCELLED)
    return SourceError::CANCELLED;
  return std::nullopt;
}

std::optional<SourceError> drawingError(portals::drawing::Error error) {
  using E = portals::drawing::Error;
  if (error == E::WOULD_BLOCK)
    return SourceError::WOULD_BLOCK;
  if (error == E::ALLOCATION_FAILURE)
    return SourceError::NO_MEMORY;
  if (error == E::CANCELLED)
    return SourceError::CANCELLED;
  if (error == E::RASTER_FAILURE)
    return SourceError::WOULD_BLOCK;
  return std::nullopt;
}
#endif
} // namespace

std::expected<std::optional<NativePrepared>, SourceError>
prepareNativeGraphic(NativeGraphics &state, const Paragraph &paragraph, BookFormat format,
                     const PortalsDocumentPresentation &presentation,
                     const std::shared_ptr<portals::SourceBudget> &budget, std::stop_token stop) {
#if READER_ENABLE_NATIVE_MATH || READER_ENABLE_NATIVE_DIAGRAMS || READER_ENABLE_NATIVE_PLOTS || READER_ENABLE_NATIVE_CHEMISTRY
  if (stop.stop_requested())
    return std::unexpected(SourceError::CANCELLED);
  if (format != BookFormat::MARKDOWN || !paragraph.preformatted || !presentation.renderedBlocks ||
      presentation.graphicViewportWidth <= 0 || presentation.graphicFontHeight <= 0)
    return std::nullopt;
  bool math = false, diagram = false, plot = false;
  bool chemical = false, structure = false;
#  if READER_ENABLE_NATIVE_CHEMISTRY
  chemical = paragraph.codeLanguage == "math";
  structure = paragraph.codeLanguage == "chemfig";
#  endif
#  if READER_ENABLE_NATIVE_MATH
  math = paragraph.codeLanguage == "math";
#  endif
#  if READER_ENABLE_NATIVE_DIAGRAMS
  diagram = paragraph.codeLanguage == "mermaid";
#  endif
#  if READER_ENABLE_NATIVE_PLOTS
  plot = paragraph.codeLanguage == "plot";
#  endif
  if (!math && !diagram && !plot && !chemical && !structure)
    return std::nullopt;
  auto scratch = budget->reserve({.bytes = MAX_GRAPHIC_INPUT_BYTES});
  if (!scratch)
    return std::unexpected(scratch.error());
  std::array<char, MAX_GRAPHIC_INPUT_BYTES> bytes{};
  std::size_t size = 0;
  for (const auto &span : paragraph.spans) {
    if (span.text.size() > bytes.size() - size)
      return std::nullopt;
    std::copy(span.text.begin(), span.text.end(), bytes.begin() + size);
    size += span.text.size();
  }
  std::string_view text(bytes.data(), size);
  constexpr std::string_view WHITESPACE = " \t\n\r";
  const auto first = text.find_first_not_of(WHITESPACE);
  if (first == std::string_view::npos)
    return std::nullopt;
  text = text.substr(first, text.find_last_not_of(WHITESPACE) - first + 1);
#  if READER_ENABLE_NATIVE_CHEMISTRY
  if (chemical) {
    chemical = text.starts_with("\\ce{") && text.ends_with("}");

    if (chemical) {
      math = false;
      text = text.substr(4, text.size() - 5);

      if (!reader_chemistry::validateChemicalFormula(text, MAX_GRAPHIC_INPUT_BYTES, 128))
        return std::nullopt;
    }
  }

  if (structure && !reader_chemistry::validateStructure(text, MAX_GRAPHIC_INPUT_BYTES, 128))
    return std::nullopt;
#  endif

  if (!math && !diagram && !plot && !chemical && !structure)
    return std::nullopt;
#  if READER_ENABLE_NATIVE_MATH
  if (math && !reader_math::validateFormula(text, MAX_GRAPHIC_INPUT_BYTES, 128))
    return std::nullopt;
#  endif
#  if READER_ENABLE_NATIVE_DIAGRAMS
  if (diagram && !reader_diagrams::validateMermaid(text, MAX_GRAPHIC_INPUT_BYTES, 128))
    return std::nullopt;
#  endif
#  if READER_ENABLE_NATIVE_PLOTS
  std::optional<reader_plots::FunctionPlot> plotSpec;

  if (plot) {
    auto parsed = reader_plots::parsePlot(text);

    if (!parsed)
      return std::nullopt;

    plotSpec = *parsed;
  }
#  endif
  // Only immutable font leases cross the lock; every scene retains its own lease.
  auto loadFont = [&](GraphicFont choice) -> std::expected<portals::drawing::Font, SourceError> {
    if (!validGraphicFont(choice))
      return std::unexpected(SourceError::INVALID_ARGUMENT);

    std::lock_guard lock(state.mutex);
    auto &slot = state.fonts[static_cast<std::size_t>(choice)];

    if (!slot) {
      using Font = portals::drawing::Font;
      auto face = choice == GraphicFont::SANS   ? Font::builtinSans(budget)
                  : choice == GraphicFont::MONO ? Font::builtinMono(budget)
                                                : Font::builtinSerif(budget);

      if (!face) {
        if (auto error = drawingError(face.error()))
          return std::unexpected(*error);

        return std::unexpected(SourceError::CALLBACK_FAILED);
      }

      slot = std::move(*face);
    }

    return *slot;
  };
  auto font = loadFont((math || chemical) ? presentation.formulaFont : presentation.labelFont);

  if (!font)
    return std::unexpected(font.error());
  auto fg = presentation.palette.foreground;
  portals::drawing::Color foreground{fg.red, fg.green, fg.blue};
  auto bg = presentation.palette.background;
  portals::drawing::Color background{bg.red, bg.green, bg.blue};
  auto prepare = [&](auto prepared) -> std::expected<std::optional<NativePrepared>, SourceError> {
    if (!prepared) {
      if (auto error = retryError(prepared.error()))
        return std::unexpected(*error);
      using E = std::remove_cvref_t<decltype(prepared.error())>;
      if (prepared.error() == E::INVALID_INPUT || prepared.error() == E::UNSUPPORTED || prepared.error() == E::LIMIT)
        return std::nullopt;
      return std::unexpected(SourceError::CALLBACK_FAILED);
    }
    return std::optional<NativePrepared>{NativePrepared{std::move(prepared->scene), prepared->extent}};
  };
#  if READER_ENABLE_NATIVE_CHEMISTRY
  if (chemical || structure) {
    reader_chemistry::Options options;

    options.fontHeight = presentation.graphicFontHeight;
    options.maxWidth = presentation.graphicViewportWidth;
    options.foreground = foreground;
    options.fill = background;

    if (chemical)
      return prepare(reader_chemistry::prepareChemicalFormula(text, *font, budget, options, stop));

    return prepare(reader_chemistry::prepareStructure(text, *font, budget, options, stop));
  }
#  endif
#  if READER_ENABLE_NATIVE_MATH
  if (math) {
    reader_math::Options options;
    options.fontHeight = presentation.graphicFontHeight;
    options.maxWidth = presentation.graphicViewportWidth;
    options.foreground = foreground;
    return prepare(reader_math::prepareFormula(text, *font, budget, options, stop));
  }
#  endif
#  if READER_ENABLE_NATIVE_DIAGRAMS
  if (diagram) {
    reader_diagrams::Options options;
    options.fontHeight = presentation.graphicFontHeight;
    options.maxWidth = presentation.graphicViewportWidth;
    options.foreground = foreground;
    options.fill = background;
    return prepare(reader_diagrams::prepareMermaid(text, *font, budget, options, stop));
  }
#  endif
#  if READER_ENABLE_NATIVE_PLOTS
  if (plotSpec) {
    reader_plots::Options options;

    options.maxWidth = std::min(720, presentation.graphicViewportWidth);
    options.fontHeight = std::clamp(presentation.graphicFontHeight * 0.75, 12.0, 24.0);
    options.foreground = foreground;

    const auto accent = presentation.palette.accent;
    const auto selection = presentation.palette.selection;

    options.curve = {accent.red, accent.green, accent.blue};
    options.fill = {selection.red, selection.green, selection.blue};
    options.grid = {static_cast<unsigned char>((fg.red + bg.red * 3) / 4),
                    static_cast<unsigned char>((fg.green + bg.green * 3) / 4),
                    static_cast<unsigned char>((fg.blue + bg.blue * 3) / 4)};

#    if READER_ENABLE_NATIVE_MATH
    auto formulaFont = loadFont(presentation.formulaFont);

    if (!formulaFont)
      return std::unexpected(formulaFont.error());

    return prepare(reader_plot_math::prepareFunctionPlot(*plotSpec, *font, *formulaFont, budget, options, stop));
#    else
    return prepare(reader_plots::prepareFunctionPlot(*plotSpec, *font, budget, options, stop));
#    endif
  }
#  endif
#else
  (void)state;
  (void)paragraph;
  (void)format;
  (void)presentation;
  (void)budget;
  (void)stop;
#endif
  return std::nullopt;
}

std::expected<portals::RasterImage, SourceError>
rasterNativeGraphic(const NativePrepared &prepared, const PortalsDocumentPresentation &presentation,
                    const std::shared_ptr<portals::RasterContext> &raster, std::stop_token stop) {
  auto bg = presentation.palette.background;
  auto render = [&](const auto &scene) -> std::expected<portals::RasterImage, SourceError> {
    auto image = scene.render(*raster, prepared.extent, {bg.red, bg.green, bg.blue}, stop);

    if (!image) {
      using Error = std::remove_cvref_t<decltype(image.error())>;

      if constexpr (std::is_same_v<Error, portals::drawing::Error>) {
        if (auto error = drawingError(image.error()))
          return std::unexpected(*error);
      } else {
        if (auto error = retryError(image.error()))
          return std::unexpected(*error);
      }

      return std::unexpected(SourceError::WOULD_BLOCK);
    }

    return std::move(*image);
  };
#if READER_ENABLE_NATIVE_PLOTS && READER_ENABLE_NATIVE_MATH
  return std::visit(render, prepared.scene);
#else
  return render(prepared.scene);
#endif
}
} // namespace reader::detail
