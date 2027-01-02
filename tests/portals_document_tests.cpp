// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/book_layout.hpp>
#include <reader/image.hpp>
#include <reader/portals_document.hpp>
#include <reader/portals_page.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <future>
#include <iostream>
#include <limits>
#include <new>
#include <source_location>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "image_allocation_fixture.hpp"

namespace allocation_probe {
thread_local bool failNext{};
thread_local bool inspectNextArray{};
thread_local bool failNextArray{};
const void *watchedArray{};
portals::SourceBudget *arrayRoot{};
std::size_t arrayAllocationBytes{}, arrayAdmissionBytes{}, arrayRetirementThreshold{}, arrayMinimumBytes{};
bool arrayDestroyed{}, arrayChargedDuringDestruction{};
const void *watched{};
portals::SourceBudget *root{};
std::size_t baseline{};
bool destroyed{}, chargedDuringDestruction{};

void observe(void *storage) noexcept {
  if (watchedArray && storage == watchedArray) {
    arrayDestroyed = true;
    arrayChargedDuringDestruction = arrayRoot && arrayRoot->usage().bytes > arrayRetirementThreshold;
  }

  if (storage == watched) {
    destroyed = true;
    chargedDuringDestruction = root && root->usage().bytes > baseline;
  }
}
} // namespace allocation_probe

void *operator new(std::size_t bytes) {
  if (std::exchange(allocation_probe::failNext, false)) {
    throw std::bad_alloc();
  }
  if (auto *storage = std::malloc(bytes ? bytes : 1)) {
    return storage;
  }
  throw std::bad_alloc();
}

void *operator new[](std::size_t bytes) {
  // A smaller, independent typography array may precede the link index under test.
  const bool inspect = allocation_probe::inspectNextArray && bytes >= allocation_probe::arrayMinimumBytes;

  if (inspect) {
    allocation_probe::inspectNextArray = false;
  }

  if (inspect) {
    allocation_probe::arrayAllocationBytes = bytes;
    allocation_probe::arrayAdmissionBytes = allocation_probe::arrayRoot->usage().bytes;

    if (std::exchange(allocation_probe::failNextArray, false)) {
      throw std::bad_alloc();
    }
  }

  auto *storage = ::operator new(bytes);

  if (inspect) {
    allocation_probe::watchedArray = storage;
  }

  return storage;
}

void operator delete[](void *storage) noexcept {
  ::operator delete(storage);
}

void operator delete[](void *storage, std::size_t) noexcept {
  ::operator delete(storage);
}

void operator delete(void *storage) noexcept {
  allocation_probe::observe(storage);
  std::free(storage);
}

void operator delete(void *storage, std::size_t) noexcept {
  allocation_probe::observe(storage);
  std::free(storage);
}

namespace {
using namespace portals;
using namespace reader;

void check(bool value, std::source_location where = std::source_location::current()) {
  if (!value) {
    throw std::runtime_error("SDK document check failed at line " + std::to_string(where.line()));
  }
}

template <class Function> auto worker(Function function) {
  return std::async(std::launch::async, std::move(function)).get();
}

struct Resources {
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<RasterContext> raster;

  Resources() {
    auto budget = SourceBudget::create({.maxBytes = 32 * 1024 * 1024});
    check(budget.has_value());
    root = *budget;
    RasterOptions options;
    options.budget = root;
    auto context = RasterContext::create(options);
    check(context.has_value());
    raster = std::make_shared<RasterContext>(std::move(*context));
  }
};

#if READER_ENABLE_NATIVE_CHEMISTRY
void chemicalRingDefersAdmissionAfterText() {
  Resources resources;
  auto book = std::make_unique<Document>();

  book->format = BookFormat::MARKDOWN;

  Paragraph text;

  text.spans = {{"Text before the chemical structure."}};
  book->blocks.emplace_back(std::move(text));

  Paragraph ring;

  ring.preformatted = true;
  ring.codeLanguage = "chemfig";
  ring.spans = {{"*6(-=-=-=)"}};
  book->blocks.emplace_back(std::move(ring));

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value());

  auto presentation = adapter->presentation();

  presentation.graphicViewportWidth = 300;
  presentation.graphicFontHeight = 24;
  check(adapter->setPresentation(presentation).has_value());

  auto source = adapter->source();
  auto request = source->begin(adapter->revision());

  check(request.has_value());

  auto first = worker([source, command = *request] {
    return source->load(command);
  });

  check(first.has_value() && first->fragments().size() == 1);
  check(std::holds_alternative<MixedTextFragment>(first->fragments().front()));
  check(resources.raster->usage().resources == 0);
  check(first->continuation().edge != SourceEdge::FINAL_END);
  request->start = {SourceAnchorKind::CURSOR, first->continuation().next, {}};

  auto second = worker([source, command = *request] {
    return source->load(command);
  });

  check(second.has_value() && second->fragments().size() == 1);
  check(std::holds_alternative<MixedImageFragment>(second->fragments().front()));
}
#endif

void chemicalBlocksPreserveCanonicalSource() {
  const std::array<std::pair<std::string_view, std::string_view>, 12> cases{{
    {"math", "\\ce{H2O}"},
    {"math", "\\ce{SO4^2-}"},
    {"chemfig", "*6(-=-=-=)"},
    {"chemfig", "**6(------)"},
    {"chemfig", "*6(-(-OH)=-=-=)"},
    {"chemfig", "**6(-(-OH)-----)"},
    {"chemfig", "*6(-=-=(-OH)-=)"},
    {"chemfig", "*6(-(-OH)=(-OH)-=-=)"},
    {"chemfig", "**6(-(-OH)-(-OH)-(-OH)-(-OH)-(-OH)-(-OH))"},
    {"chemfig", "*6((-OH)-=-=-=(-OH))"},
    {"math", "\\ce{SO4^2-} trailing"},
    {"math", "\\ce{H2O}\\ce{H2O}"},
  }};

  for (std::size_t index = 0; index < cases.size(); ++index) {
    const auto &[language, content] = cases[index];

    for (const int width : {260, 300}) {
      for (bool rendered : {true, false}) {
        Resources resources;
        auto book = std::make_unique<Document>();

        book->format = BookFormat::MARKDOWN;

        Paragraph paragraph;

        paragraph.preformatted = true;
        paragraph.codeLanguage = language;
        paragraph.spans = {{std::string(content)}};
        book->blocks.emplace_back(std::move(paragraph));

        auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

        check(adapter.has_value());

        auto presentation = adapter->presentation();

        presentation.graphicViewportWidth = width;
        presentation.graphicFontHeight = 30;
        presentation.renderedBlocks = rendered;
        check(adapter->setPresentation(presentation).has_value());

        auto source = adapter->source();
        auto request = source->begin(adapter->revision());

        check(request.has_value());

        auto page = worker([source, command = *request] {
          return source->load(command);
        });

        check(page.has_value() && !page->fragments().empty());

        const bool imageExpected = READER_ENABLE_NATIVE_CHEMISTRY && rendered && index < 9;

        if (imageExpected) {
          const auto *image = std::get_if<MixedImageFragment>(&page->fragments().front());

          check(image && image->image.valid());
          check(image->image.budget() == resources.root);
          check(image->transparent_color == presentation.palette.background);
        } else {
          const auto *text = std::get_if<MixedTextFragment>(&page->fragments().front());

          check(text && text->bytes == content && text->blockEnd);
          check(resources.raster->usage().resources == 0);
        }

        check(std::get<Paragraph>(adapter->document()->blocks[0]).spans[0].text == content);
      }
    }
  }
}

#if READER_ENABLE_NATIVE_MATH && READER_ENABLE_NATIVE_DIAGRAMS
void unsupportedNativeDiagramsRemainSource() {
  const std::array<std::pair<std::string_view, std::string_view>, 5> cases{{
    {"mermaid", "sequenceDiagram\nA->>B: hello"},
    {"mermaid", "flowchart LR\nA --> B\nA --> C\nB --> D\nC --> D"},
    {"mermaid", "flowchart LR\nA --> B --> A"},
    {"mermaid", "flowchart LR\nA(Round) --> B[Box]"},
    {"diagram", "Input -> Process -> Output"},
  }};

  for (const auto &[language, content] : cases) {
    Resources resources;
    auto book = std::make_unique<Document>();
    book->format = BookFormat::MARKDOWN;
    Paragraph paragraph;
    paragraph.preformatted = true;
    paragraph.codeLanguage = language;
    paragraph.spans = {{std::string(content)}};
    book->blocks.emplace_back(std::move(paragraph));

    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
    check(adapter.has_value());
    auto presentation = adapter->presentation();
    presentation.graphicViewportWidth = 1000;
    presentation.graphicFontHeight = 24;
    check(adapter->setPresentation(presentation).has_value());

    auto source = adapter->source();
    auto request = source->begin(adapter->revision());
    check(request.has_value());
    auto page = worker([source, command = *request] {
      return source->load(command);
    });
    check(page.has_value() && !page->fragments().empty());
    const auto *text = std::get_if<MixedTextFragment>(&page->fragments().front());
    check(text && text->bytes == content && text->blockEnd);
    check(resources.raster->usage().resources == 0);
  }
}

void supportedExpandedNativeGraphicsRender() {
  const std::array<std::pair<std::string_view, std::string_view>, 3> cases{{
    {"mermaid", "flowchart LR\nA --> B\nA --> C"},
    {"math", "\\sqrt{1+x^2}"},
    {"math", "\\begin{pmatrix}1 & 2 \\\\ 3 & 4\\end{pmatrix}"},
  }};

  for (const auto &[language, content] : cases) {
    Resources resources;
    auto book = std::make_unique<Document>();
    book->format = BookFormat::MARKDOWN;
    Paragraph paragraph;
    paragraph.preformatted = true;
    paragraph.codeLanguage = language;
    paragraph.spans = {{std::string(content)}};
    book->blocks.emplace_back(std::move(paragraph));

    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
    check(adapter.has_value());
    auto presentation = adapter->presentation();
    presentation.graphicViewportWidth = 1000;
    presentation.graphicFontHeight = 24;
    check(adapter->setPresentation(presentation).has_value());

    auto source = adapter->source();
    auto request = source->begin(adapter->revision());
    check(request.has_value());
    auto page = worker([source, command = *request] {
      return source->load(command);
    });
    check(page.has_value() && !page->fragments().empty());
    const auto *image = std::get_if<MixedImageFragment>(&page->fragments().front());
    check(image && image->image.valid());
    check(image->image.budget() == resources.root);
    check(image->transparent_color == presentation.palette.background);
    check(std::get<Paragraph>(adapter->document()->blocks[0]).spans[0].text == content);
  }
}

void nativeRootPressureRetainsImageKind() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->format = BookFormat::MARKDOWN;
  Paragraph paragraph;
  paragraph.preformatted = true;
  paragraph.codeLanguage = "math";
  paragraph.spans = {{"E=mc^2\n"}};
  book->blocks.emplace_back(std::move(paragraph));
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto anchor = adapter->verifiedAnchor(0, 2);
  check(anchor.has_value());
  auto presentation = adapter->presentation();
  presentation.graphicViewportWidth = 1000;
  presentation.graphicFontHeight = 24;
  const auto revision = adapter->setPresentation(presentation);
  check(revision.has_value());
  auto source = adapter->source();

  // Warm the shared face and release the first page and pixels before applying pressure.
  {
    auto request = source->begin(*revision, {}, *anchor);
    check(request.has_value());
    auto page = worker([source, command = *request] {
      return source->load(command);
    });
    check(page.has_value() && !page->fragments().empty() &&
          std::holds_alternative<MixedImageFragment>(page->fragments().front()));
  }
  const auto page = MixedDocumentOptions{};
  const auto available = resources.root->options().maxBytes - resources.root->usage().bytes;
  check(available > page.pageBytes + page.envelopeBytes);
  auto pressure = resources.root->reserve({available - page.pageBytes - page.envelopeBytes});
  check(pressure.has_value());
  auto request = source->begin(*revision, {}, *anchor);
  check(request.has_value());
  auto denied = worker([source, command = *request] {
    return source->load(command);
  });
  check(!denied && denied.error() == SourceError::WOULD_BLOCK);
  pressure = std::unexpected(SourceError::CLOSED);

  // Use a new request generation for the same canonical anchor and presentation revision.
  request = source->begin(*revision, {}, *anchor);
  check(request.has_value());
  auto retried = worker([source, command = *request] {
    return source->load(command);
  });
  check(retried.has_value() && !retried->fragments().empty() &&
        std::holds_alternative<MixedImageFragment>(retried->fragments().front()));
  check(adapter->revision() == *revision);
}

void nativeFontRevisionsAreIndependent() {
  Resources resources;
  auto book = std::make_unique<Document>();

  book->format = BookFormat::MARKDOWN;

  for (const auto &[language, text] :
       {std::pair{"math", "E=mc^2"}, std::pair{"mermaid", "flowchart LR\nA[Input] --> B[Process] --> C[Output]"}}) {
    Paragraph paragraph;

    paragraph.preformatted = true;
    paragraph.codeLanguage = language;
    paragraph.spans = {{text}};
    book->blocks.emplace_back(std::move(paragraph));
  }

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value());

  auto source = adapter->source();
  auto presentation = adapter->presentation();

  presentation.graphicViewportWidth = 300;
  presentation.graphicFontHeight = 24;

  const auto pixels = [&](std::size_t block) {
    const auto anchor = adapter->anchor(block);

    check(anchor.has_value());

    const auto request = source->begin(adapter->revision(), {}, *anchor);

    check(request.has_value());

    const auto slice = worker([source, command = *request] {
      return source->load(command);
    });

    check(slice.has_value() && !slice->fragments().empty());
    check(std::holds_alternative<MixedImageFragment>(slice->fragments().front()));

    const auto bytes = std::get<MixedImageFragment>(slice->fragments().front()).image.pixels();

    return std::vector<unsigned char>(bytes.begin(), bytes.end());
  };

  for (const auto theme : {ThemeMode::DARK, ThemeMode::LIGHT}) {
    presentation.palette = resolveReaderTheme(theme);
    presentation.formulaFont = GraphicFont::SERIF;
    presentation.labelFont = GraphicFont::SERIF;
    check(adapter->setPresentation(presentation).has_value());

    const auto originalFormula = pixels(0);
    const auto originalDiagram = pixels(1);
    const auto stale = source->begin(adapter->revision());

    check(stale.has_value());
    presentation.formulaFont = GraphicFont::SANS;
    check(adapter->setPresentation(presentation).has_value());

    const auto rejected = worker([source, command = *stale] {
      return source->load(command);
    });

    check(!rejected && rejected.error() == SourceError::REVISION_CHANGED);

    const auto sansFormula = pixels(0);

    check(sansFormula != originalFormula && pixels(1) == originalDiagram);
    presentation.labelFont = GraphicFont::MONO;
    check(adapter->setPresentation(presentation).has_value());
    check(pixels(0) == sansFormula && pixels(1) != originalDiagram);
    presentation.formulaFont = GraphicFont::MONO;
    check(adapter->setPresentation(presentation).has_value());
    check(pixels(0) != originalFormula && pixels(0) != sansFormula);
    presentation.labelFont = GraphicFont::SANS;
    check(adapter->setPresentation(presentation).has_value());
    check(pixels(1) != originalDiagram);

    const auto accepted = adapter->revision();

    presentation.formulaFont = static_cast<GraphicFont>(99);
    check(!adapter->setPresentation(presentation) && adapter->revision() == accepted);
    presentation.formulaFont = GraphicFont::SERIF;
    presentation.labelFont = static_cast<GraphicFont>(99);
    check(!adapter->setPresentation(presentation) && adapter->revision() == accepted);
  }
}

void nativeGraphicBlocksPreserveCanonicalDocument() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->format = BookFormat::MARKDOWN;
  Paragraph math;
  math.preformatted = true;
  math.codeLanguage = "math";
  math.spans = {{"E=mc^2\n"}};
  book->blocks.emplace_back(std::move(math));
  Paragraph diagram;
  diagram.preformatted = true;
  diagram.codeLanguage = "mermaid";
  diagram.spans = {{"flowchart LR\nA[Input] --> B[Process] --> C[Output]\n"}};
  book->blocks.emplace_back(std::move(diagram));
  Paragraph bad;
  bad.preformatted = true;
  bad.codeLanguage = "math";
  bad.spans = {{"\\unsupported{x}\n"}};
  book->blocks.emplace_back(std::move(bad));
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto canonical = adapter->verifiedAnchor(0, 2);
  check(canonical.has_value());
  auto presentation = adapter->presentation();
  presentation.graphicViewportWidth = 1000;
  presentation.graphicFontHeight = 24;
  check(adapter->setPresentation(presentation).has_value());
  auto source = adapter->source();
  auto request = source->begin(adapter->revision(), {}, *canonical);
  check(request.has_value());
  auto image = worker([source, command = *request] {
    return source->load(command);
  });
  check(image.has_value() && !image->fragments().empty());
  check(std::holds_alternative<MixedImageFragment>(image->fragments().front()));
  check(image->revealedAnchor().has_value() &&
        std::get<MixedImagePosition>(image->revealedAnchor()->position).fraction == 0);
  auto endAnchor = adapter->verifiedAnchor(0, std::string_view("E=mc^2\n").size());
  check(endAnchor.has_value());
  auto endRequest = source->begin(adapter->revision(), {}, *endAnchor);
  check(endRequest.has_value());
  auto endImage = worker([source, command = *endRequest] {
    return source->load(command);
  });
  check(endImage.has_value() && endImage->revealedAnchor().has_value() &&
        std::get<MixedImagePosition>(endImage->revealedAnchor()->position).fraction == MixedImagePosition::IMAGE_END);
  auto &graphic = std::get<MixedImageFragment>(image->fragments().front());
  check(graphic.image.budget() == resources.root);
  check(graphic.transparent_color == presentation.palette.background);
  check(std::get<Paragraph>(adapter->document()->blocks[0]).spans[0].text == "E=mc^2\n");
  auto secondAnchor = adapter->anchor(1);
  request = source->begin(adapter->revision(), {}, *secondAnchor);
  check(request.has_value());
  auto second = worker([source, command = *request] {
    return source->load(command);
  });
  check(second.has_value() && std::holds_alternative<MixedImageFragment>(second->fragments().front()));
  check(std::get<MixedImageFragment>(second->fragments().front()).transparent_color == presentation.palette.background);
  auto badAnchor = adapter->anchor(2);
  request = source->begin(adapter->revision(), {}, *badAnchor);
  check(request.has_value());
  auto fallback = worker([source, command = *request] {
    return source->load(command);
  });
  check(fallback.has_value() && std::holds_alternative<MixedTextFragment>(fallback->fragments().front()));
  for (const auto mode : {ThemeMode::LIGHT, ThemeMode::DARK, ThemeMode::AUTO}) {
    presentation.palette = resolveReaderTheme(mode, RgbColor{216, 222, 233}, RgbColor{40, 44, 52});
    check(adapter->setPresentation(presentation).has_value());
    const auto themedRequest = source->begin(adapter->revision());
    check(themedRequest.has_value());
    const auto themed = worker([source, command = *themedRequest] {
      return source->load(command);
    });
    check(themed.has_value() && std::holds_alternative<MixedImageFragment>(themed->fragments().front()));
    const auto &generated = std::get<MixedImageFragment>(themed->fragments().front());
    check(generated.transparent_color == presentation.palette.background);
    const auto pixels = generated.image.pixels();
    check(pixels[0] == presentation.palette.background.red && pixels[1] == presentation.palette.background.green &&
          pixels[2] == presentation.palette.background.blue);
  }
  presentation.renderedBlocks = false;
  auto next = adapter->setPresentation(presentation);
  check(next.has_value());
  MixedAnchor imageAnchor{source->resource(), *next - 1, MixedImagePosition{RowId{1, 1}, 0}};
  request = source->begin(*next, {}, imageAnchor);
  check(request.has_value());
  auto text = worker([source, command = *request] {
    return source->load(command);
  });
  check(text.has_value() && std::holds_alternative<MixedTextFragment>(text->fragments().front()));
  auto staleRequest = *request;
  presentation.graphicFontHeight = 25;
  check(adapter->setPresentation(presentation).has_value());
  auto stale = worker([source, command = staleRequest] {
    return source->load(command);
  });
  check(!stale && stale.error() == SourceError::REVISION_CHANGED);
  auto cancelledRequest = source->begin(adapter->revision());
  check(cancelledRequest.has_value());
  std::stop_source cancelled;
  cancelled.request_stop();
  auto stopped = worker([source, command = *cancelledRequest, token = cancelled.get_token()] {
    return source->load(command, token);
  });
  check(!stopped && stopped.error() == SourceError::CANCELLED);
  presentation.graphicViewportWidth = -1;
  check(!adapter->setPresentation(presentation));
  presentation.graphicViewportWidth = 1000;
  presentation.graphicFontHeight = -1;
  check(!adapter->setPresentation(presentation));

  auto single = std::make_unique<Document>();
  single->format = BookFormat::MARKDOWN;
  Paragraph lastMath;
  lastMath.preformatted = true;
  lastMath.codeLanguage = "math";
  lastMath.spans = {{"E=mc^2\n"}};
  single->blocks.emplace_back(std::move(lastMath));
  auto singleAdapter = PortalsDocument::create(std::move(single), resources.root, resources.raster);
  check(singleAdapter.has_value());
  auto singleAnchor = singleAdapter->verifiedAnchor(0, 2);
  check(singleAnchor.has_value());
  auto singlePresentation = singleAdapter->presentation();
  singlePresentation.graphicViewportWidth = 1000;
  singlePresentation.graphicFontHeight = 24;
  check(singleAdapter->setPresentation(singlePresentation).has_value());
  auto singleSource = singleAdapter->source();
  auto singleRequest = singleSource->begin(singleAdapter->revision(), {}, *singleAnchor);
  check(singleRequest.has_value());
  auto singleImage = worker([singleSource, command = *singleRequest] {
    return singleSource->load(command);
  });
  check(singleImage.has_value() && !singleImage->fragments().empty() &&
        std::holds_alternative<MixedImageFragment>(singleImage->fragments().front()));

  // Unknown off-screen visual kinds must not become incorrect context hints.
  auto contextBook = std::make_unique<Document>();
  contextBook->format = BookFormat::MARKDOWN;
  Paragraph firstText;
  firstText.spans = {{"before"}};
  contextBook->blocks.emplace_back(std::move(firstText));
  Paragraph contextGraphic;
  contextGraphic.preformatted = true;
  contextGraphic.codeLanguage = "math";
  contextGraphic.spans = {{"E=mc^2"}};
  contextBook->blocks.emplace_back(std::move(contextGraphic));
  auto contextAdapter = PortalsDocument::create(std::move(contextBook), resources.root, resources.raster);
  check(contextAdapter.has_value());
  auto firstAnchor = contextAdapter->anchor(0);
  auto secondAnchor2 = contextAdapter->anchor(1);
  check(firstAnchor.has_value() && secondAnchor2.has_value());
  check(contextAdapter->setPresentation(singlePresentation).has_value());
  auto contextSource = contextAdapter->source();
  auto firstRequest = contextSource->begin(contextAdapter->revision(), {}, *firstAnchor);
  check(firstRequest.has_value());
  auto firstPage = worker([contextSource, command = *firstRequest] {
    return contextSource->load(command);
  });
  check(firstPage.has_value() && !firstPage->blockContext().has_value());

  auto previousBook = std::make_unique<Document>();
  previousBook->format = BookFormat::MARKDOWN;
  Paragraph previousGraphic;
  previousGraphic.preformatted = true;
  previousGraphic.codeLanguage = "mermaid";
  previousGraphic.spans = {{"flowchart LR\nA[Input] --> B[Process] --> C[Output]"}};
  previousBook->blocks.emplace_back(std::move(previousGraphic));
  Paragraph lastText;
  lastText.spans = {{"after"}};
  previousBook->blocks.emplace_back(std::move(lastText));
  auto previousAdapter = PortalsDocument::create(std::move(previousBook), resources.root, resources.raster);
  check(previousAdapter.has_value());
  auto lastAnchor = previousAdapter->anchor(1);
  check(lastAnchor.has_value());
  check(previousAdapter->setPresentation(singlePresentation).has_value());
  auto previousSource = previousAdapter->source();
  auto lastRequest = previousSource->begin(previousAdapter->revision(), {}, *lastAnchor);
  check(lastRequest.has_value());
  auto lastPage = worker([previousSource, command = *lastRequest] {
    return previousSource->load(command);
  });
  check(lastPage.has_value() && !lastPage->blockContext().has_value());
}
#endif

void canonicalFragmentsAndLinks() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph paragraph;
  paragraph.preformatted = true;
  paragraph.geometry.leftInset = .25;
  paragraph.spans = {{"a\xCC\x81\t"}, {"line\n\xC2\x85", true}};
  paragraph.spans.front().link = "destination";
  book->blocks.emplace_back(std::move(paragraph));
  Paragraph destination;
  destination.spans = {{"target"}};
  book->blocks.emplace_back(std::move(destination));
  book->anchors.emplace("destination", 1);
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  check(std::get<Paragraph>(adapter->document()->blocks[0]).spans[1].text == "line\n ");
  const auto rounded = adapter->legacyAnchor(0, .1);
  check(rounded.has_value() && std::get<MixedTextPosition>(rounded->position).byteOffset == 0);
  auto source = adapter->source();
  auto request = source->begin(1, {}, {}, {.maxTextBytes = 1, .maxFragments = 1, .maxSpans = 1});
  check(request.has_value());
  std::string first;
  bool linked{};
  for (int page = 0; page < 64; ++page) {
    auto slice = worker([source, command = *request] {
      return source->load(command);
    });
    check(slice.has_value());
    for (const auto &fragment : slice->fragments()) {
      const auto &text = std::get<MixedTextFragment>(fragment);
      check(text.bytes.size() <= 1);
      if (text.block.value == 1) {
        first += text.bytes;
        check(text.format.wrap == MixedParagraphWrap::PREFORMATTED);
        check(text.format.spanPolicy == MixedSpanPolicy::CLUSTER_FIRST);
        check(text.format.leftInset == .25);
        if (!text.spans.empty() && text.spans.front().link) {
          linked = true;
          check(std::get<MixedTextPosition>(text.spans.front().link->position).block.value == 2);
        }
      }
    }
    if (slice->continuation().edge == SourceEdge::FINAL_END) {
      break;
    }
    request->start = {SourceAnchorKind::CURSOR, slice->continuation().next, {}};
  }
  check(first == "a\xCC\x81\tline\n " && linked);
  check(adapter->verifiedAnchor(0, 3).has_value());
  auto invalidSaved = adapter->verifiedAnchor(0, 1);
  check(!invalidSaved && invalidSaved.error() == SourceError::INVALID_CURSOR);
  auto interior = adapter->anchor(0, 1);
  check(interior.has_value());
  auto reveal = source->begin(1, {}, *interior);
  check(reveal.has_value());
  auto rejected = worker([source, command = *reveal] {
    return source->load(command);
  });
  check(!rejected && rejected.error() == SourceError::INVALID_CURSOR);
  auto start = adapter->anchor(0);
  check(start.has_value());
  PortalsDocumentPresentation presentation;
  presentation.alignment = Alignment::JUSTIFY;
  presentation.selection = PortalsTextSelection{1, 0, 6};
  auto revision = adapter->setPresentation(presentation);
  check(revision.has_value() && *revision == 2);
  reveal = source->begin(2, {}, *start);
  auto remapped = worker([source, command = *reveal] {
    return source->load(command);
  });
  check(remapped.has_value() && remapped->revealedAnchor()->revision == 2);
  auto wrongThread = worker([&] {
    return adapter->setPresentation({});
  });
  check(!wrongThread && wrongThread.error() == SourceError::WRONG_THREAD);
}

void structuredBlockMetadata() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph paragraph;

  paragraph.quoteDepth = 1;
  paragraph.quoteIndents = {2};
  paragraph.listIndent = 2;
  paragraph.listMarker = "- ";
  paragraph.listMarkerOffset = 0;
  paragraph.spans = {{"authored text"}};
  book->blocks.emplace_back(std::move(paragraph));

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value());

  auto source = adapter->source();
  auto command = source->begin(1, {}, {}, {.maxTextBytes = 1, .maxFragments = 1, .maxSpans = 1});
  std::string authored;

  check(command.has_value());

  for (int page = 0; page < 32; ++page) {
    auto slice = worker([source, command = *command] {
      return source->load(command);
    });

    check(slice.has_value());

    for (const auto &fragment : slice->fragments()) {
      const auto &text = std::get<MixedTextFragment>(fragment);

      authored += text.bytes;
      check(text.structure != nullptr);
      check(text.structure->quoteDepth == 1 && text.structure->quoteIndents[0] == 2);
      check(text.structure->contentIndent == 2 && text.structure->markerBytes == 2);
      check(text.structure->firstLineMarkerOffset == 0);
      check(std::string_view(text.structure->firstLineMarker.data(), text.structure->markerBytes) == "- ");
    }

    if (slice->continuation().edge == SourceEdge::FINAL_END) {
      break;
    }

    command->start = {SourceAnchorKind::CURSOR, slice->continuation().next, {}};
  }

  check(authored == "authored text");
  check(adapter->verifiedAnchor(0, 0).has_value());
}

void structuredTableRanges() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph paragraph;

  paragraph.spans = {{"first | second | third"}};
  paragraph.tableGroup = 1;
  paragraph.tableHeader = true;
  paragraph.tableCells = {{0, 5, Alignment::LEFT, 10}, {8, 14, Alignment::RIGHT, 10}, {17, 22, Alignment::CENTER, 10}};
  book->blocks.emplace_back(std::move(paragraph));

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value());

  PortalsDocumentPresentation presentation;

  presentation.tableViewportColumns = 10;
  presentation.tableFirstColumn = 1;
  check(adapter->setPresentation(presentation).has_value());

  auto source = adapter->source();
  auto command = source->begin(adapter->revision());
  auto descriptor = worker([source, command = *command] {
    return source->load(command);
  });

  check(descriptor.has_value() && descriptor->fragments().size() == 1);

  const auto &text = std::get<MixedTextFragment>(descriptor->fragments().front());

  check(text.bytes.empty() && text.blockEnd && text.offset == 0 && text.structure && text.structure->table.has_value());

  const auto table = *text.structure->table;

  check(table.sourceBytes == 22 && table.totalColumns == 3 && table.firstColumn == 1 && table.cellCount == 2);
  check(table.header && table.cells[0].begin == 8 && table.cells[0].end == 14);
  check(table.cells[0].alignment == MixedParagraphAlignment::RIGHT);

  command = source->begin(adapter->revision(), {SourceAnchorKind::CURSOR, table.cells[0].start, {}}, {},
                          {.maxTextBytes = 1, .maxFragments = 1, .maxSpans = 1});
  std::string copied;
  auto offset = table.cells[0].begin;

  while (offset < table.cells[0].end) {
    auto slice = worker([source, command = *command] {
      return source->load(command);
    });

    check(slice.has_value() && slice->fragments().size() == 1);

    const auto &part = std::get<MixedTextFragment>(slice->fragments().front());

    check(part.block == text.block && part.offset == offset && !part.blockEnd &&
          (!part.structure || !part.structure->table));
    copied += part.bytes;
    offset += part.bytes.size();
    command->start = {SourceAnchorKind::CURSOR, slice->continuation().next, {}};
  }

  check(copied == "second");
  check(adapter->verifiedAnchor(0, 8).has_value());

  command = source->begin(adapter->revision(), {SourceAnchorKind::CURSOR, table.cells[1].start, {}});

  auto lastCell = worker([source, command = *command] {
    return source->load(command);
  });

  check(lastCell.has_value() && lastCell->continuation().edge == SourceEdge::FINAL_END);
  command->start = {SourceAnchorKind::CURSOR, lastCell->continuation().next, {}};

  auto end = worker([source, command = *command] {
    return source->load(command);
  });

  check(end.has_value() && end->fragments().empty() && end->continuation().edge == SourceEdge::FINAL_END);

  presentation.tableViewportColumns = 0;
  check(!adapter->setPresentation(presentation));
}

void tableSemanticAnchorBoundaries() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph leading;

  leading.spans = {{"a | \xCC\x81x"}};
  leading.tableGroup = 1;
  leading.tableCells = {{0, 1, Alignment::LEFT, 4}, {4, 7, Alignment::LEFT, 4}};
  book->blocks.emplace_back(std::move(leading));

  Paragraph trailing;

  trailing.spans = {{"a\xD8\x80 | b"}};
  trailing.tableGroup = 2;
  trailing.tableCells = {{0, 3, Alignment::LEFT, 4}, {6, 7, Alignment::LEFT, 4}};
  book->blocks.emplace_back(std::move(trailing));

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value());
  check(adapter->verifiedAnchor(0, 4).has_value());
  check(!adapter->verifiedAnchor(0, 5));
  check(adapter->verifiedAnchor(0, 6).has_value());
  check(adapter->verifiedAnchor(1, 3).has_value());

  const auto rounded = adapter->legacyAnchor(0, .75);

  check(rounded.has_value() && std::get<MixedTextPosition>(rounded->position).byteOffset == 4);
}

void tableAdmissionScalarBoundaries() {
  const auto admit = [](std::vector<Span> spans, std::vector<TableCell> cells, bool valid) {
    Resources resources;
    auto book = std::make_unique<Document>();
    Paragraph paragraph;

    paragraph.spans = std::move(spans);
    paragraph.tableGroup = 1;
    paragraph.tableCells = std::move(cells);
    book->blocks.emplace_back(std::move(paragraph));

    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

    check(adapter.has_value() == valid);

    if (!valid) {
      check(adapter.error() == SourceError::INVALID_REPLY);
    }
  };

  // U+00E9 occupies bytes [0,2); neither endpoint may address its second byte.
  admit({{"\xC3\xA9"}}, {{1, 2, Alignment::LEFT, 4}}, false);
  admit({{"\xC3\xA9"}}, {{0, 1, Alignment::LEFT, 4}}, false);
  admit({{"\xC3\xA9"}}, {{1, 1, Alignment::LEFT, 4}}, false);
  admit({{"\xC3\xA9"}}, {{0, 2, Alignment::LEFT, 4}}, true);

  // Ordered endpoints traverse empty spans and scalar boundaries between styles.
  admit({{"A"}, {""}, {"\xC3\xA9"}, {"B"}}, {{2, 3, Alignment::LEFT, 4}}, false);
  admit({{"A"}, {""}, {"\xC3\xA9"}, {"B"}}, {{0, 2, Alignment::LEFT, 4}}, false);
  admit({{"A"}, {""}, {"\xC3\xA9"}, {"B"}, {""}},
        {{0, 1, Alignment::LEFT, 4}, {1, 3, Alignment::LEFT, 4}, {3, 4, Alignment::LEFT, 4}}, true);
  admit({{"A"}, {""}, {"\xC3\xA9"}, {"B"}},
        {{0, 1, Alignment::LEFT, 4}, {1, 1, Alignment::LEFT, 4}, {3, 4, Alignment::LEFT, 4}}, true);

  // Admission validates offsets after C1 controls shrink to canonical spaces.
  admit({{"\xC2\x85"}, {"\xC3\xA9"}}, {{1, 2, Alignment::LEFT, 4}}, false);
  admit({{"\xC2\x85"}, {"\xC3\xA9"}}, {{1, 3, Alignment::LEFT, 4}}, true);
}

void fb2SeparatorsKeepReadingPaper() {
  for (const auto theme : {ThemeMode::DARK, ThemeMode::LIGHT}) {
    Resources resources;
    auto book = std::make_unique<Document>();

    book->format = BookFormat::FB2;
    book->blocks.emplace_back(Paragraph{});

    Paragraph code;

    code.preformatted = true;
    book->blocks.emplace_back(std::move(code));

    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

    check(adapter.has_value());

    auto presentation = adapter->presentation();

    presentation.palette = resolveReaderTheme(theme);
    check(adapter->setPresentation(presentation).has_value());

    const auto source = adapter->source();
    const auto request = source->begin(adapter->revision());

    check(request.has_value());

    const auto page = worker([source, command = *request] {
      return source->load(command);
    });

    check(page.has_value() && page->fragments().size() == 2);

    const auto &spacer = std::get<MixedTextFragment>(page->fragments()[0]);
    const auto &codeLine = std::get<MixedTextFragment>(page->fragments()[1]);

    check(spacer.bytes.empty() && spacer.blockEnd && !spacer.format.rowBackground);
    check(codeLine.bytes.empty() && codeLine.format.rowBackground == presentation.palette.codeSurface);
  }
}

void codeBackgroundDistinguishesBlocksFromInline() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph code;
  code.preformatted = true;
  code.codeGroup = 1;
  code.spans = {{"short\n\nlonger"}};
  book->blocks.emplace_back(code);
  Paragraph empty = code;
  empty.spans.clear();
  book->blocks.emplace_back(empty);
  Paragraph prose;
  prose.spans = {{"Use "}, {"inline"}};
  prose.spans.back().code = true;
  book->blocks.emplace_back(prose);
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  const auto source = adapter->source();
  auto request = source->begin(1);
  check(request.has_value());
  auto slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value());

  bool codeSeen{}, emptySeen{}, proseSeen{}, inlineSeen{};
  for (const auto &fragment : slice->fragments()) {
    const auto &text = std::get<MixedTextFragment>(fragment);
    if (text.block.value == 1) {
      codeSeen = true;
      check(text.format.rowBackground == adapter->presentation().palette.codeSurface);
    } else if (text.block.value == 2) {
      emptySeen = true;
      check(text.bytes.empty() && text.format.rowBackground == adapter->presentation().palette.codeSurface);
    } else if (text.block.value == 3) {
      proseSeen = true;
      check(!text.format.rowBackground);
      if (text.bytes == "inline") {
        inlineSeen = true;
        check(!text.spans.empty() &&
              text.spans.front().style.background == adapter->presentation().palette.codeSurface);
      }
    }
  }
  check(codeSeen && emptySeen && proseSeen && inlineSeen);

  auto presentation = adapter->presentation();
  presentation.selection = PortalsTextSelection{0, 0, 5};
  const auto revision = adapter->setPresentation(presentation);
  check(revision.has_value());
  auto selectedRequest = source->begin(*revision);
  auto selected = worker([source, command = *selectedRequest] {
    return source->load(command);
  });
  check(selected.has_value());
  const auto &selectedCode = std::get<MixedTextFragment>(selected->fragments().front());
  check(selectedCode.format.rowBackground == presentation.palette.codeSurface);
  check(!selectedCode.spans.empty() &&
        selectedCode.spans.front().style.background == presentation.palette.searchBackground);
}

void literalTextBackgroundRequiresCodeEvidence() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->format = BookFormat::TEXT;
  Paragraph prose;
  prose.preformatted = true;
  prose.spans = {{"Literal prose"}};
  book->blocks.emplace_back(prose);
  Paragraph code = prose;
  code.syntaxLanguage = "python";
  book->blocks.emplace_back(code);
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  const auto source = adapter->source();
  auto request = source->begin(1);
  auto slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value() && slice->fragments().size() == 2);
  const auto &plain = std::get<MixedTextFragment>(slice->fragments()[0]);
  const auto &listing = std::get<MixedTextFragment>(slice->fragments()[1]);

  check(!plain.format.rowBackground);
  check(plain.spans.front().style.background == adapter->presentation().palette.background);
  check(plain.spans.front().style.foreground == adapter->presentation().palette.foreground);
  check(listing.format.rowBackground == adapter->presentation().palette.codeSurface);
  check(listing.spans.front().style.background == adapter->presentation().palette.codeSurface);

  auto light = adapter->presentation();

  light.palette = resolveReaderTheme(ThemeMode::LIGHT);
  check(adapter->setPresentation(light).has_value());
  request = source->begin(adapter->revision());
  check(request.has_value());
  slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value() && slice->fragments().size() == 2);
  check(std::get<MixedTextFragment>(slice->fragments()[0]).spans.front().style.background == light.palette.background);
  check(std::get<MixedTextFragment>(slice->fragments()[1]).spans.front().style.background == light.palette.codeSurface);
}

void paletteRevision() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph paragraph;
  paragraph.spans = {{"linked"}, {" code"}};
  paragraph.spans[0].link = "destination";
  paragraph.spans[1].token = CodeToken::NUMBER;
  book->blocks.emplace_back(std::move(paragraph));
  book->anchors.emplace("destination", 0);
  book->resources["pixel"].bytes = {0, 0,  2,    0, 0, 0, 0, 0, 0, 0,   0,   0,  3,  0,  1,
                                    0, 32, 0x28, 0, 0, 0, 0, 0, 0, 255, 128, 30, 20, 10, 255};
  book->blocks.emplace_back(ImageBlock{"pixel", "image"});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto source = adapter->source();
  auto firstRequest = source->begin(adapter->revision());
  check(firstRequest.has_value());
  auto old = worker([source, command = *firstRequest] {
    return source->load(command);
  });
  check(old.has_value());
  const auto &oldText = std::get<MixedTextFragment>(old->fragments().front());
  const auto oldStyle = oldText.spans.front().style;
  check(oldText.bytes == "linked" && oldText.spans.front().link.has_value());
  auto imageAnchor = adapter->anchor(1);
  check(imageAnchor.has_value());
  auto imageRequest = source->begin(1, {}, *imageAnchor);
  check(imageRequest.has_value());
  auto oldImage = worker([source, command = *imageRequest] {
    return source->load(command);
  });
  check(oldImage.has_value());
  const auto oldPixels = std::get<MixedImageFragment>(oldImage->fragments().front()).image.pixels();
  const std::vector<std::uint8_t> originalPixels(oldPixels.begin(), oldPixels.end());
  check(!originalPixels.empty());

  auto presentation = adapter->presentation();
  presentation.palette = resolveReaderTheme(ThemeMode::LIGHT);
  presentation.selection = PortalsTextSelection{0, 0, 6};
  const auto revision = adapter->setPresentation(presentation);
  check(revision.has_value() && *revision == 2);
  check(adapter->setPresentation(presentation) == revision);
  auto nextRequest = source->begin(*revision);
  auto next = worker([source, command = *nextRequest] {
    return source->load(command);
  });
  check(next.has_value());
  const auto &newText = std::get<MixedTextFragment>(next->fragments().front());
  check(newText.bytes == oldText.bytes && newText.spans.front().link.has_value());
  check(newText.spans.front().style.foreground == presentation.palette.searchForeground &&
        newText.spans.front().style.background == presentation.palette.searchBackground);
  check(oldText.spans.front().style == oldStyle && oldStyle != newText.spans.front().style);
  imageAnchor = adapter->anchor(1);
  check(imageAnchor.has_value());
  imageRequest = source->begin(*revision, {}, *imageAnchor);
  check(imageRequest.has_value());
  auto newImage = worker([source, command = *imageRequest] {
    return source->load(command);
  });
  check(newImage.has_value());
  const auto newPixels = std::get<MixedImageFragment>(newImage->fragments().front()).image.pixels();
  check(std::ranges::equal(originalPixels, newPixels));
}

void tableHeaderStyles() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph header;

  header.tableHeader = true;
  header.spans = {{"label"}, {"code"}, {"number"}, {"link"}};
  header.spans[1].code = true;
  header.spans[2].token = CodeToken::NUMBER;
  header.spans[3].link = "destination";
  book->blocks.emplace_back(std::move(header));
  Paragraph body;
  body.spans = {{"body"}};
  book->blocks.emplace_back(std::move(body));
  book->anchors.emplace("destination", 1);

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto source = adapter->source();
  auto presentation = adapter->presentation();

  for (const auto mode : {ThemeMode::DARK, ThemeMode::LIGHT}) {
    presentation.palette = resolveReaderTheme(mode);
    check(adapter->setPresentation(presentation).has_value());
    auto request = source->begin(adapter->revision());
    check(request.has_value());
    auto slice = worker([source, command = *request] {
      return source->load(command);
    });
    check(slice.has_value());
    unsigned seen{};

    for (const auto &fragment : slice->fragments()) {
      const auto &text = std::get<MixedTextFragment>(fragment);
      if (text.bytes.empty()) {
        continue;
      }
      const auto &style = text.spans.front().style;
      if (text.bytes == "label") {
        check(style.bold && style.foreground == presentation.palette.accent &&
              style.background == presentation.palette.background && !text.format.rowBackground);
        ++seen;
      } else if (text.bytes == "code") {
        check(style.bold && style.foreground == presentation.palette.inlineCode &&
              style.background == presentation.palette.codeSurface);
        ++seen;
      } else if (text.bytes == "number") {
        check(style.bold &&
              style.foreground == presentation.palette.codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
        ++seen;
      } else if (text.bytes == "link") {
        check(style.bold && style.underline && style.foreground == presentation.palette.accent);
        ++seen;
      } else if (text.bytes == "body") {
        check(!style.bold && style.foreground == presentation.palette.foreground &&
              style.background == presentation.palette.background);
        ++seen;
      }
    }
    check(seen == 5);
  }

  presentation.selection = PortalsTextSelection{0, 0, 5};
  check(adapter->setPresentation(presentation).has_value());
  auto request = source->begin(adapter->revision());
  check(request.has_value());
  auto slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value());
  const auto &selected = std::get<MixedTextFragment>(slice->fragments().front()).spans.front().style;
  check(selected.bold && selected.foreground == presentation.palette.searchForeground &&
        selected.background == presentation.palette.searchBackground);
}

void boldSearchRemainsVisible() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph paragraph;
  Span bold{"bold"};
  bold.bold = true;
  paragraph.spans.push_back(bold);
  book->blocks.emplace_back(std::move(paragraph));
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto presentation = adapter->presentation();
  presentation.palette = resolveReaderTheme(ThemeMode::AUTO, RgbColor{0, 0, 0}, RgbColor{223, 142, 29});
  auto revision = adapter->setPresentation(presentation);
  check(revision.has_value());
  auto source = adapter->source();
  auto request = source->begin(*revision);
  check(request.has_value());
  auto before = worker([source, command = *request] {
    return source->load(command);
  });
  check(before.has_value());
  const auto initial = std::get<MixedTextFragment>(before->fragments().front()).spans.front().style;
  check(initial.bold);
  presentation.selection = PortalsTextSelection{0, 0, 4};
  revision = adapter->setPresentation(presentation);
  check(revision.has_value());
  request = source->begin(*revision);
  check(request.has_value());
  auto after = worker([source, command = *request] {
    return source->load(command);
  });
  check(after.has_value());
  const auto selected = std::get<MixedTextFragment>(after->fragments().front()).spans.front().style;
  check(selected.bold && selected.background != initial.background);
}

void linkIndexOrderAndStyledGroups() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph first;

  first.spans = {{"plain "}, {"one"}, {"bold", true}, {"code"}, {" two"}, {" gap "}, {"again"}, {"empty"}};
  first.spans[1].link = "https://example.test/one";
  first.spans[2].link = first.spans[1].link;
  first.spans[3].link = first.spans[1].link;
  first.spans[3].code = true;
  first.spans[4].link = "mailto:reader@example.test";
  first.spans[6].link = first.spans[1].link;
  first.spans[7].text.clear();
  first.spans[7].link = first.spans[1].link;
  book->blocks.emplace_back(std::move(first));
  book->blocks.emplace_back(ImageBlock{"missing", "not decoded by address inspection"});
  Paragraph last;

  last.spans = {{"internal"}, {"next"}};
  last.spans[0].link = "chapter";
  last.spans[1].link = "https://example.test/one";
  book->blocks.emplace_back(std::move(last));
  book->anchors.emplace("chapter", 2);

  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);

  check(adapter.has_value() && adapter->linkCount() == 5);
  const auto document = adapter->document();
  const auto &paragraph = std::get<Paragraph>(document->blocks[0]);
  const auto firstLink = adapter->linkAt(0);
  const auto secondLink = adapter->linkAt(1);
  const auto repeatedLink = adapter->linkAt(2);
  const auto internal = adapter->linkAt(3);
  const auto finalLink = adapter->linkAt(4);

  check(firstLink && firstLink->block == 0 && firstLink->address == "https://example.test/one" &&
        firstLink->spans.data() == paragraph.spans.data() + 1 && firstLink->spans.size() == 3);
  check(firstLink->spans[1].bold && firstLink->spans[2].code);
  check(firstLink->address.data() == paragraph.spans[1].link.data());
  check(secondLink && secondLink->block == 0 && secondLink->address == "mailto:reader@example.test" &&
        secondLink->spans.size() == 1);
  check(repeatedLink && repeatedLink->block == 0 && repeatedLink->spans.size() == 2 &&
        repeatedLink->spans.data() == paragraph.spans.data() + 6);
  check(internal && internal->block == 2 && internal->address == "chapter");
  check(finalLink && finalLink->block == 2 && finalLink->address == firstLink->address);
  check(!adapter->linkAt(5) && !adapter->linkAt(std::numeric_limits<std::size_t>::max()));
  check(adapter->target("chapter").has_value());
  check(adapter->target("https://example.test/one").error() == SourceError::ROW_NOT_FOUND);

  const auto before = resources.root->usage();
  const auto imageBytes = resources.raster->usage().resident_bytes;

  allocation_probe::failNext = true;
  const auto allocationFreeCount = adapter->linkCount();
  const auto allocationFreeLink = adapter->linkAt(4);
  const bool noAllocation = allocation_probe::failNext;

  allocation_probe::failNext = false;
  check(noAllocation && allocationFreeCount == 5 && allocationFreeLink->address == firstLink->address);
  check(resources.root->usage().bytes == before.bytes && resources.root->usage().work == before.work &&
        resources.root->usage().pages == before.pages && resources.raster->usage().resident_bytes == imageBytes);
  check(!adapter->hasUnavailableImages());

  auto presentation = adapter->presentation();

  presentation.palette = resolveReaderTheme(ThemeMode::LIGHT);
  presentation.images = false;
  check(adapter->setPresentation(presentation).has_value());
  check(adapter->linkCount() == 5 && adapter->linkAt(0)->spans.data() == firstLink->spans.data() &&
        adapter->linkAt(0)->address.data() == firstLink->address.data());

  auto moved = std::move(*adapter);

  check(adapter->linkCount() == 0 && !adapter->linkAt(0));
  check(moved.linkCount() == 5 && moved.linkAt(0)->address == firstLink->address);
}

std::unique_ptr<Document> indexedBook(std::size_t count) {
  auto book = std::make_unique<Document>();
  Paragraph paragraph;

  paragraph.spans.reserve(count);

  for (std::size_t index = 0; index < count; ++index) {
    Span span{"label"};

    span.link = index % 2 ? "one" : "two";
    paragraph.spans.push_back(std::move(span));
  }

  book->blocks.emplace_back(std::move(paragraph));

  return book;
}

void linkIndexAdmissionAndOwnerRetirement() {
  constexpr std::size_t LINK_COUNT = 4096;
  allocation_probe::arrayMinimumBytes = LINK_COUNT * 3 * sizeof(std::size_t);
  Resources resources;
  const auto initial = resources.root->usage().bytes;
  std::shared_ptr<MixedDocumentSource> source;
  std::shared_ptr<const Document> document;
  std::optional<PortalsDocumentLink> borrowed;

  allocation_probe::arrayRoot = resources.root.get();
  allocation_probe::inspectNextArray = true;
  allocation_probe::arrayDestroyed = false;
  allocation_probe::arrayChargedDuringDestruction = false;

  {
    auto adapter = PortalsDocument::create(indexedBook(LINK_COUNT), resources.root, resources.raster);

    check(adapter.has_value() && adapter->linkCount() == LINK_COUNT);
    check(!allocation_probe::inspectNextArray && allocation_probe::watchedArray);
    check(allocation_probe::arrayAllocationBytes >= LINK_COUNT * 3 * sizeof(std::size_t));
    source = adapter->source();
    document = adapter->document();
    borrowed = adapter->linkAt(LINK_COUNT - 1);
    allocation_probe::arrayRetirementThreshold = allocation_probe::arrayAdmissionBytes - 1;
  }

  check(!allocation_probe::arrayDestroyed && borrowed && borrowed->address == "one" &&
        borrowed->spans.front().text == "label");
  const auto admitted = resources.root->usage().bytes;

  borrowed.reset();
  source.reset();
  check(allocation_probe::arrayDestroyed && allocation_probe::arrayChargedDuringDestruction);
  check(resources.root->usage().bytes < admitted);
  const auto documentBytes = resources.root->usage().bytes - initial;

  check(allocation_probe::arrayAdmissionBytes >= initial + documentBytes + allocation_probe::arrayAllocationBytes);
  check(std::get<Paragraph>(document->blocks.front()).spans.back().link == "one");
  document.reset();
  check(resources.root->usage().bytes == initial);
  allocation_probe::watchedArray = nullptr;
  allocation_probe::arrayRoot = nullptr;

  // This fixture has one block: admit its typography facts, but leave no room for the link index.
  constexpr std::size_t TYPOGRAPHY_INDEX_BYTES = sizeof(BookParagraphTraits);
  auto pressure =
    resources.root->reserve({resources.root->options().maxBytes - initial - documentBytes - TYPOGRAPHY_INDEX_BYTES});

  check(pressure.has_value());
  allocation_probe::arrayRoot = resources.root.get();
  allocation_probe::inspectNextArray = true;

  auto denied = PortalsDocument::create(indexedBook(LINK_COUNT), resources.root, resources.raster);

  check(!denied && denied.error() == SourceError::WOULD_BLOCK && allocation_probe::inspectNextArray);
  allocation_probe::inspectNextArray = false;
  pressure = std::unexpected(SourceError::CLOSED);
  check(resources.root->usage().bytes == initial);

  allocation_probe::inspectNextArray = true;
  allocation_probe::failNextArray = true;

  auto failed = PortalsDocument::create(indexedBook(LINK_COUNT), resources.root, resources.raster);

  check(!failed && failed.error() == SourceError::NO_MEMORY && !allocation_probe::failNextArray);
  check(!allocation_probe::inspectNextArray && resources.root->usage().bytes == initial);
  allocation_probe::arrayRoot = nullptr;

  auto empty = PortalsDocument::create(std::make_unique<Document>(), resources.root, resources.raster);

  check(empty.has_value() && empty->linkCount() == 0 && !empty->linkAt(0));
}

void typographyTraitsAdmissionAndRetirement() {
  constexpr std::size_t BLOCK_COUNT = 4096;
  const auto makeBook = [] {
    auto book = std::make_unique<Document>();
    book->blocks.resize(BLOCK_COUNT);

    return book;
  };
  Resources resources;
  const auto initial = resources.root->usage().bytes;
  std::shared_ptr<const Document> retained;

  allocation_probe::arrayRoot = resources.root.get();
  allocation_probe::arrayMinimumBytes = 0;
  allocation_probe::inspectNextArray = true;
  allocation_probe::watchedArray = nullptr;
  allocation_probe::arrayDestroyed = false;
  allocation_probe::arrayChargedDuringDestruction = false;

  {
    auto adapter = PortalsDocument::create(makeBook(), resources.root, resources.raster);

    check(adapter.has_value() && !allocation_probe::inspectNextArray && allocation_probe::watchedArray);
    check(allocation_probe::arrayAllocationBytes >= BLOCK_COUNT * sizeof(BookParagraphTraits));
    retained = adapter->document();
    allocation_probe::arrayRetirementThreshold = allocation_probe::arrayAdmissionBytes - 1;
  }

  check(allocation_probe::arrayDestroyed && allocation_probe::arrayChargedDuringDestruction);
  const auto documentBytes = resources.root->usage().bytes - initial;

  check(allocation_probe::arrayAdmissionBytes >= initial + documentBytes + allocation_probe::arrayAllocationBytes);
  retained.reset();
  check(resources.root->usage().bytes == initial);
  allocation_probe::watchedArray = nullptr;

  // The immutable book fits; its independent typography index must be refused before allocation.
  auto pressure = resources.root->reserve({resources.root->options().maxBytes - initial - documentBytes});

  check(pressure.has_value());
  allocation_probe::inspectNextArray = true;
  auto denied = PortalsDocument::create(makeBook(), resources.root, resources.raster);

  check(!denied && denied.error() == SourceError::WOULD_BLOCK && allocation_probe::inspectNextArray);
  allocation_probe::inspectNextArray = false;
  pressure = std::unexpected(SourceError::CLOSED);
  check(resources.root->usage().bytes == initial);

  allocation_probe::inspectNextArray = true;
  allocation_probe::failNextArray = true;
  auto failed = PortalsDocument::create(makeBook(), resources.root, resources.raster);

  check(!failed && failed.error() == SourceError::NO_MEMORY && !allocation_probe::failNextArray);
  check(!allocation_probe::inspectNextArray && resources.root->usage().bytes == initial);
  allocation_probe::arrayRoot = nullptr;
}

void admittedAliasesAndFailure() {
  Resources resources;
  const auto initial = resources.root->usage().bytes;
  std::shared_ptr<const Document> pin;
  {
    auto book = std::make_unique<Document>();
    book->title.assign(12000, 't');
    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
    check(adapter.has_value());
    pin = adapter->document();
    check(resources.root->usage().bytes > initial + 12000);
  }
  check(resources.root->usage().bytes >= initial + 12000);
  pin.reset();
  check(resources.root->usage().bytes == initial);
  auto book = std::make_unique<Document>();
  book->blocks.emplace_back(Paragraph{{Span{"\xED\xA0\x80"}}});
  auto invalid = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(!invalid && invalid.error() == SourceError::INVALID_REPLY);
  check(resources.root->usage().bytes == initial);
  auto root = SourceBudget::create({.maxBytes = 8192});
  check(root.has_value());
  book = std::make_unique<Document>();
  book->title.assign(12000, 'x');
  auto denied = PortalsDocument::create(std::move(book), *root, resources.raster);
  check(!denied && denied.error() == SourceError::WOULD_BLOCK);
  check((*root)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
}

void failedAdoptionRetainsCreditThroughDestruction() {
  Resources resources;
  const auto baseline = resources.root->usage().bytes;
  enum class Failure {
    OVERSIZED,
    INVALID_UTF8,
    SHARED_OWNER_ALLOCATION
  };
  for (auto failure : {Failure::OVERSIZED, Failure::INVALID_UTF8, Failure::SHARED_OWNER_ALLOCATION}) {
    auto book = std::make_unique<Document>();
    Paragraph paragraph;
    paragraph.spans = {{failure == Failure::INVALID_UTF8 ? "\xED\xA0\x80" : "oversized text"}};
    book->blocks.emplace_back(std::move(paragraph));
    allocation_probe::watched = book.get();
    allocation_probe::root = resources.root.get();
    allocation_probe::baseline = baseline;
    allocation_probe::destroyed = false;
    allocation_probe::chargedDuringDestruction = false;
    Limits limits;
    if (failure == Failure::OVERSIZED) {
      limits.maxTextParagraphBytes = 2;
    }
    allocation_probe::failNext = failure == Failure::SHARED_OWNER_ALLOCATION;
    auto rejected = PortalsDocument::create(std::move(book), resources.root, resources.raster, limits);
    check(!rejected);
    check(rejected.error() == (failure == Failure::OVERSIZED      ? SourceError::PAGE_TOO_LARGE
                               : failure == Failure::INVALID_UTF8 ? SourceError::INVALID_REPLY
                                                                  : SourceError::NO_MEMORY));
    check(allocation_probe::destroyed && allocation_probe::chargedDuringDestruction);
    allocation_probe::watched = nullptr;
    allocation_probe::root = nullptr;
    check(resources.root->usage().bytes == baseline);
  }
}

void hiddenImageAnchorsAndHeading() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->blocks.emplace_back(ImageBlock{"missing", "a\xCC\x81 long alternative text with enough words to reflow"});
  Paragraph heading;
  heading.heading = 2;
  heading.spans = {{"Heading"}};
  book->blocks.emplace_back(std::move(heading));
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto original = adapter->anchor(0);
  check(original.has_value() && std::holds_alternative<MixedImagePosition>(original->position));
  auto revision = adapter->setPresentation({.alignment = Alignment::RIGHT, .images = false});
  check(revision.has_value());
  auto source = adapter->source();
  auto interior = adapter->anchor(0, 4);
  check(interior.has_value());
  for (auto limit : {1U, 7U, 32U}) {
    auto request = source->begin(*revision, {}, *interior, {.maxTextBytes = limit});
    check(request.has_value());
    auto slice = worker([source, command = *request] {
      return source->load(command);
    });
    check(slice.has_value() && slice->revealedAnchor() == std::optional<MixedAnchor>(*interior));
    std::uint64_t previous{};
    for (const auto &fragment : slice->fragments()) {
      if (const auto *text = std::get_if<MixedTextFragment>(&fragment); text && text->block.value == 1) {
        check(text->offset >= previous);
        previous = text->offset + text->bytes.size();
      }
    }
  }
  auto insideCluster = adapter->anchor(0, 1);
  auto request = source->begin(*revision, {}, *insideCluster);
  auto rejected = worker([source, command = *request] {
    return source->load(command);
  });
  check(!rejected && rejected.error() == SourceError::INVALID_CURSOR);
  request = source->begin(*revision, {}, *original);
  rejected = worker([source, command = *request] {
    return source->load(command);
  });
  check(!rejected && rejected.error() == SourceError::ROW_NOT_FOUND);
  auto headingAnchor = adapter->anchor(1);
  request = source->begin(*revision, {}, *headingAnchor);
  auto headingSlice = worker([source, command = *request] {
    return source->load(command);
  });
  check(headingSlice.has_value());
  check(std::get<MixedTextFragment>(headingSlice->fragments().front()).format.alignment ==
        MixedParagraphAlignment::CENTER);
  auto tooLong = std::make_unique<Document>();
  tooLong->blocks.emplace_back(ImageBlock{"unused", "long alternative"});
  Limits limits;
  limits.maxTextParagraphBytes = 2;
  auto denied = PortalsDocument::create(std::move(tooLong), resources.root, resources.raster, limits);
  check(!denied && denied.error() == SourceError::PAGE_TOO_LARGE);
}

class MockPages final : public PageSource {
public:
  enum class Fault {
    NONE,
    DUPLICATE_ADMISSION,
    THROW_AFTER_ALLOCATION,
    CANCEL_AFTER_ALLOCATION
  };
  Fault fault{};
  mutable unsigned calls{}, admissions{}, allocations{}, destructions{};
  mutable bool destructionWasCharged{};
  std::shared_ptr<SourceBudget> root, cache;
  std::stop_source *cancellation{};

  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::CBZ;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 1;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t page, const Limits &, const PagePixelAdmission &admit,
                                             std::stop_token) const override {
    check(page == 0);
    ++calls;
    admit(12);
    ++admissions;
    if (fault == Fault::DUPLICATE_ADMISSION) {
      admit(12);
    }
    auto *pixels = new RgbImage{{2, 2}, {3, 10, 50, 90, 150, 210, 235, 190, 172, 100, 4, 33}};
    ++allocations;
    auto result = std::shared_ptr<const RgbImage>(pixels, [this](const RgbImage *image) {
      delete image;
      ++destructions;
      destructionWasCharged = root->usage().bytes > SourceBudget::ROOT_METADATA_BYTES &&
                              cache->usage().bytes == SourceBudget::ROOT_METADATA_BYTES + 12;
    });
    if (fault == Fault::THROW_AFTER_ALLOCATION) {
      throw ReaderError(ErrorCode::IO_ERROR, "mock decode failed after allocating RGB");
    }
    if (fault == Fault::CANCEL_AFTER_ALLOCATION && cancellation) {
      cancellation->request_stop();
    }
    return result;
  }

private:
  std::filesystem::path path_{"mock.cbz"};
  std::string title_{"Mock"};
  std::vector<PageInfo> pages_{{"one", 0}};
};

ImageViewportRequest pageRequest(const std::shared_ptr<ImageViewportSource> &source, const Resources &resources) {
  return {source->resource(),
          1,
          1,
          {2, 2},
          {{1, 1}, 1, RasterGeometryProvenance::EXPLICIT_OVERRIDE, resources.raster->domainId()},
          {}};
}

void verticalTileReuse(bool oneFrame) {
  Resources resources;
  constexpr std::size_t TILE_BYTES = 7 * 5 * 3;

  if (oneFrame) {
    RasterOptions limits;
    limits.budget = resources.root;
    limits.max_resident_bytes = TILE_BYTES;
    limits.max_resource_bytes = TILE_BYTES;
    resources.raster = std::make_shared<RasterContext>(RasterContext::create(limits).value());
  }

  auto book = std::make_shared<MockPages>();
  book->root = resources.root;
  book->cache = SourceBudget::create({.maxBytes = SourceBudget::ROOT_METADATA_BYTES + 12}).value();
  auto source = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, book->cache).value();
  auto request = pageRequest(source, resources);
  request.viewport = {7, 5};
  request.settings.mode = ImageViewportMode::ACTUAL_SIZE;
  request.settings.zoomPercent = 750;
  const RgbImage original{{2, 2}, {3, 10, 50, 90, 150, 210, 235, 190, 172, 100, 4, 33}};
  RasterImage pinned;
  std::vector<std::uint8_t> first;

  const auto move = [&](int x, int y) {
    request.settings.pan = {x, y};
    ++request.generation;
    auto frame = worker([source, request] {
      return source->prepare(request);
    });

    check(frame.has_value());
    const auto &placement = (*frame)->placement;
    const auto &area = placement.crop;
    const auto size = placement.scaledExtent;
    const auto expected = scaleCrop(original, {size.width, size.height}, area.x, area.y, {area.width, area.height});
    const auto pixels = (*frame)->tile.pixels();

    check(std::ranges::equal(pixels, expected.pixels));

    if (!oneFrame && !pinned.valid()) {
      pinned = (*frame)->tile;
      first = expected.pixels;
    }

    check(!pinned.valid() || std::ranges::equal(pinned.pixels(), first));
  };

  move(0, 0);
  move(0, 1);
  move(0, 4);
  move(0, 2);
  move(0, 10);
  move(1, 9);
  request.settings.zoomPercent = 600;
  move(1, 6);
  request.viewport = {6, 4};
  move(1, 5);

  check(book->calls == 1);
  source.reset();
  check(book->destructions == 1 && book->destructionWasCharged);
  check(resources.raster->usage().resident_bytes == (oneFrame ? 0 : TILE_BYTES));
  pinned = {};
  check(resources.raster->usage().resident_bytes == 0);
}

void pageAdmissionAndOwnership() {
  Resources resources;
  auto cache = SourceBudget::create({.maxBytes = SourceBudget::ROOT_METADATA_BYTES + 12});
  check(cache.has_value());
  auto book = std::make_shared<MockPages>();
  book->root = resources.root;
  book->cache = *cache;
  auto first = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache);
  auto second = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache);
  check(first.has_value() && second.has_value() && book->calls == 0);
  auto request = pageRequest(*first, resources);
  auto frame = worker([source = *first, request] {
    return source->prepare(request);
  });
  check(frame.has_value() && book->calls == 1 && book->admissions == 1 && book->allocations == 1);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES + 12);
  const auto beforeRejected = resources.root->usage().bytes;
  request = pageRequest(*second, resources);
  auto denied = worker([source = *second, request] {
    return source->prepare(request);
  });
  check(!denied && denied.error() == SourceError::WOULD_BLOCK);
  check(book->allocations == 1 && resources.root->usage().bytes == beforeRejected);
  first->reset();
  check(book->destructions == 1 && book->destructionWasCharged);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
  frame = std::unexpected(SourceError::CLOSED);
  ++request.generation;
  frame = worker([source = *second, request] {
    return source->prepare(request);
  });
  check(frame.has_value() && book->allocations == 2);
  second->reset();
  frame = std::unexpected(SourceError::CLOSED);
  check(book->destructions == 2 && book->destructionWasCharged &&
        (*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);

  book->fault = MockPages::Fault::DUPLICATE_ADMISSION;
  auto duplicate = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache);
  request = pageRequest(*duplicate, resources);
  auto failed = worker([source = *duplicate, request] {
    return source->prepare(request);
  });
  check(!failed && failed.error() == SourceError::IO_ERROR && book->allocations == 2);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
  duplicate->reset();

  book->fault = MockPages::Fault::THROW_AFTER_ALLOCATION;
  auto throwing = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache);
  request = pageRequest(*throwing, resources);
  failed = worker([source = *throwing, request] {
    return source->prepare(request);
  });
  check(!failed && failed.error() == SourceError::IO_ERROR);
  check(book->allocations == 3 && book->destructions == 3 && book->destructionWasCharged);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
  throwing->reset();

  std::stop_source cancellation;
  book->fault = MockPages::Fault::CANCEL_AFTER_ALLOCATION;
  book->cancellation = &cancellation;
  auto cancelled = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache);
  request = pageRequest(*cancelled, resources);
  failed = worker([source = *cancelled, request, stop = cancellation.get_token()] {
    return source->prepare(request, stop);
  });
  check(!failed && failed.error() == SourceError::CANCELLED);
  check(book->destructions == 4 && book->destructionWasCharged);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
}

class MockSpreadPages final : public PageSource {
public:
  mutable unsigned calls{}, allocations{}, destructions{};
  mutable bool destructionCharged{true};
  bool rejectSecond{};
  std::shared_ptr<SourceBudget> cache;

  const std::filesystem::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::CBZ;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return 17;
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t page, const Limits &, const PagePixelAdmission &admit,
                                             std::stop_token) const override {
    check(page < pages_.size());
    ++calls;

    if (rejectSecond && page == 1) {
      throw ReaderError(ErrorCode::IO_ERROR, "Second spread page fixture failed");
    }

    admit(12);
    auto *pixels = new RgbImage{{2, 2}, std::vector<std::uint8_t>(12, static_cast<std::uint8_t>(40 + page * 40))};

    ++allocations;

    return std::shared_ptr<const RgbImage>(pixels, [this](const RgbImage *image) {
      destructionCharged = destructionCharged && cache->usage().bytes >= SourceBudget::ROOT_METADATA_BYTES + 12;
      delete image;
      ++destructions;
    });
  }

private:
  std::filesystem::path path_{"spread-fixture.cbz"};
  std::string title_{"Original adjacent spread pages"};
  std::array<PageInfo, 3> pages_{{{"first", 0}, {"second", 0}, {"third", 0}}};
};

void spreadAdmissionAndOwnership() {
  Resources resources;
  auto cache = SourceBudget::create({.maxBytes = SourceBudget::ROOT_METADATA_BYTES + 24});
  auto book = std::make_shared<MockSpreadPages>();

  check(cache.has_value());
  book->cache = *cache;
  const PortalsPagePresentation presentation{.twoPages = true, .gutterPixels = 1, .background = {7, 8, 9}};
  auto source = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache, presentation);

  check(source.has_value() && book->calls == 0);
  auto request = pageRequest(*source, resources);

  request.viewport = {5, 2};
  request.settings.mode = ImageViewportMode::ACTUAL_SIZE;
  auto frame = worker([source = *source, request] {
    return source->prepare(request);
  });

  check(frame.has_value() && book->calls == 2 && book->allocations == 2);
  check((*frame)->metadata.originalExtent == RasterExtent{5, 2});
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES + 24);
  const auto pixels = (*frame)->tile.pixels();
  const std::array<std::uint8_t, 15> row{40, 40, 40, 40, 40, 40, 7, 8, 9, 80, 80, 80, 80, 80, 80};

  check(pixels.size() == 30 && std::equal(row.begin(), row.end(), pixels.begin()) &&
        std::equal(row.begin(), row.end(), pixels.begin() + 15));
  source->reset();
  check(book->destructions == 2 && book->destructionCharged &&
        (*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
  frame = std::unexpected(SourceError::CLOSED);
  source = createPortalsPage(book, 2, resources.root, resources.raster, {}, {}, *cache, presentation);
  request = pageRequest(*source, resources);
  request.viewport = {5, 2};
  request.settings.mode = ImageViewportMode::ACTUAL_SIZE;
  frame = worker([source = *source, request] {
    return source->prepare(request);
  });

  check(frame.has_value() && book->calls == 3 && book->allocations == 3);
  check((*frame)->metadata.originalExtent == RasterExtent{5, 2});
  check((*frame)->tile.pixels()[9] == 7);
  source->reset();
  frame = std::unexpected(SourceError::CLOSED);
  check(book->destructions == 3 && (*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);

  auto smallCache = SourceBudget::create({.maxBytes = SourceBudget::ROOT_METADATA_BYTES + 12});
  auto deniedBook = std::make_shared<MockSpreadPages>();

  check(smallCache.has_value());
  deniedBook->cache = *smallCache;
  source = createPortalsPage(deniedBook, 0, resources.root, resources.raster, {}, {}, *smallCache, presentation);
  request = pageRequest(*source, resources);
  auto rejected = worker([source = *source, request] {
    return source->prepare(request);
  });

  check(!rejected && rejected.error() == SourceError::PAGE_TOO_LARGE);
  check(deniedBook->calls == 2 && deniedBook->allocations == 1 && deniedBook->destructions == 1 &&
        deniedBook->destructionCharged);
  check((*smallCache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
  source->reset();
  book->rejectSecond = true;
  source = createPortalsPage(book, 0, resources.root, resources.raster, {}, {}, *cache, presentation);
  request = pageRequest(*source, resources);
  rejected = worker([source = *source, request] {
    return source->prepare(request);
  });

  check(!rejected && rejected.error() == SourceError::IO_ERROR);
  check(book->allocations == 4 && book->destructions == 4);
  check((*cache)->usage().bytes == SourceBudget::ROOT_METADATA_BYTES);
}

void unavailableImageKeepsItsKind() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->resources.emplace("bad", Resource{{1, 2, 3}, "image/png"});
  book->blocks.emplace_back(ImageBlock{"bad", "Unavailable"});
  book->blocks.emplace_back(Paragraph{{Span{"after image"}}});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value() && !adapter->hasUnavailableImages());
  auto source = adapter->source();
  auto request = source->begin(1);
  auto slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value() && adapter->hasUnavailableImages());
  check(std::holds_alternative<MixedImageFragment>(slice->fragments().front()));
  check(std::get<MixedImageFragment>(slice->fragments().front()).image.valid());
  check(!std::get<MixedImageFragment>(slice->fragments().front()).transparent_color);
  check(slice->fragments().size() == 1 && slice->continuation().edge == SourceEdge::MORE);
  request->start = {SourceAnchorKind::CURSOR, slice->continuation().next, {}};
  slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value());
  check(std::get<MixedTextFragment>(slice->fragments().back()).bytes == "after image");

  auto limitedBook = std::make_unique<Document>();
  limitedBook->resources.emplace("bad", Resource{{1, 2, 3}, "image/png"});
  limitedBook->blocks.emplace_back(ImageBlock{"bad", "Unavailable"});
  auto limited = PortalsDocument::create(std::move(limitedBook), resources.root, resources.raster);
  check(limited.has_value());
  const auto pageOptions = MixedDocumentOptions{};
  auto credits = resources.root->reserve({resources.root->options().maxBytes - resources.root->usage().bytes -
                                          pageOptions.pageBytes - pageOptions.envelopeBytes});
  check(credits.has_value());
  source = limited->source();
  request = source->begin(1);
  auto denied = worker([source, command = *request] {
    return source->load(command);
  });
  check(!denied && !limited->hasUnavailableImages());
}

void decoderAllocationFailureIsNotAnUnavailableImage() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->resources["valid"].bytes = {0, 0,  2,    0, 0, 0, 0, 0, 0, 0,   0,   0,  3,  0,  1,
                                    0, 32, 0x28, 0, 0, 0, 0, 0, 0, 255, 128, 30, 20, 10, 255};
  book->blocks.emplace_back(ImageBlock{"valid", "Image alternative"});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto source = adapter->source();
  auto request = source->begin(adapter->revision());
  check(request.has_value());
  const auto baseline = resources.root->usage().bytes;
  auto failed = worker([source, command = *request] {
    reader_test::StbiAllocationFailure failure;
    return source->load(command);
  });
  check(!failed && failed.error() == SourceError::NO_MEMORY);
  check(!adapter->hasUnavailableImages());
  check(resources.root->usage().bytes == baseline);
  request = source->begin(adapter->revision());
  auto recovered = worker([source, command = *request] {
    return source->load(command);
  });
  check(recovered.has_value());
  check(!adapter->hasUnavailableImages());
}

void decoderCapacityRetainsItsTypedCause() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->resources["valid"].bytes = {0, 0,  2,    0, 0, 0, 0, 0, 0, 0,   0,   0,  3,  0,  1,
                                    0, 32, 0x28, 0, 0, 0, 0, 0, 0, 255, 128, 30, 20, 10, 255};
  book->blocks.emplace_back(ImageBlock{"valid", "Image alternative"});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  const auto options = MixedDocumentOptions{};
  auto pressure = resources.root->reserve(
    {resources.root->options().maxBytes - resources.root->usage().bytes - options.pageBytes - options.envelopeBytes});
  check(pressure.has_value());
  auto source = adapter->source();
  auto request = source->begin(adapter->revision());
  check(request.has_value());
  auto denied = worker([source, command = *request] {
    return source->load(command);
  });
  check(!denied && denied.error() == SourceError::WOULD_BLOCK);
  check(!adapter->hasUnavailableImages());
}

void sourcePagesDeferOffscreenImageDecoding() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->resources["valid"].bytes = {0, 0,  2,    0, 0, 0, 0, 0, 0, 0,   0,   0,  3,  0,  1,
                                    0, 32, 0x28, 0, 0, 0, 0, 0, 0, 255, 128, 30, 20, 10, 255};
  book->resources["bad"].bytes = {1, 2, 3};
  book->blocks.emplace_back(Paragraph{{Span{"before"}}});
  book->blocks.emplace_back(ImageBlock{"valid", "valid illustration"});
  book->blocks.emplace_back(ImageBlock{"bad", "broken illustration"});
  book->blocks.emplace_back(Paragraph{{Span{"after"}}});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto source = adapter->source();
  auto request = source->begin(adapter->revision());
  check(request.has_value());
  const auto initialPixels = resources.raster->usage().resident_bytes;

  for (std::size_t block = 0; block != 4; ++block) {
    auto page = worker([source, command = *request] {
      return source->load(command);
    });
    check(page.has_value() && page->fragments().size() == 1);
    const auto &fragment = page->fragments().front();
    const auto id = std::visit(
      [](const auto &part) {
        return part.block.value;
      },
      fragment);
    check(id == block + 1);
    check(adapter->hasUnavailableImages() == (block >= 2));
    if (!block)
      check(resources.raster->usage().resident_bytes == initialPixels);
    check(page->continuation().edge == (block == 3 ? SourceEdge::FINAL_END : SourceEdge::MORE));
    request->start = {SourceAnchorKind::CURSOR, page->continuation().next, {}};
  }
}

void orderedContextDoesNotDecodeOffscreenImages() {
  Resources resources;
  auto book = std::make_unique<Document>();
  book->resources["bad"].bytes = {1, 2, 3};
  book->blocks.emplace_back(ImageBlock{"bad", "image alternative"});
  book->blocks.emplace_back(Paragraph{{Span{"middle"}}});
  book->blocks.emplace_back(Paragraph{{Span{"last"}}});
  auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
  check(adapter.has_value());
  auto source = adapter->source();
  const auto initialPixels = resources.raster->usage().resident_bytes;
  const auto first = adapter->anchor(0);
  const auto middle = adapter->anchor(1);
  const auto last = adapter->anchor(2);
  check(first.has_value() && middle.has_value() && last.has_value());
  auto reveal = [&](const MixedAnchor &anchor) {
    auto request = source->begin(adapter->revision(), {}, anchor, {.maxFragments = 1});
    check(request.has_value());
    return worker([source, command = *request] {
      return source->load(command);
    });
  };

  auto middleSlice = reveal(*middle);
  check(middleSlice.has_value());
  auto context = middleSlice->blockContext();
  check(context.has_value() && context->previousBlockStart == first && context->lastBlockStart == *last);
  check(std::holds_alternative<MixedImagePosition>(context->previousBlockStart->position));
  check(std::get<MixedImagePosition>(context->previousBlockStart->position).fraction == 0);
  auto lastSlice = reveal(*last);
  check(lastSlice.has_value());
  context = lastSlice->blockContext();
  check(context.has_value() && context->previousBlockStart == middle && context->lastBlockStart == *last);
  check(!adapter->hasUnavailableImages() && resources.raster->usage().resident_bytes == initialPixels);

  auto revision = adapter->setPresentation({.images = false});
  check(revision.has_value() && *revision == 2);
  auto hiddenFirst = adapter->anchor(0);
  auto hiddenLast = adapter->anchor(2);
  check(hiddenFirst.has_value() && hiddenLast.has_value());
  auto firstSlice = reveal(*hiddenFirst);
  check(firstSlice.has_value());
  context = firstSlice->blockContext();
  check(context.has_value() && !context->previousBlockStart && context->lastBlockStart == *hiddenLast);
  check(firstSlice->revealedAnchor() == hiddenFirst);
  check(std::holds_alternative<MixedTextPosition>(hiddenFirst->position));
  check(std::get<MixedTextPosition>(hiddenFirst->position).byteOffset == 0);
  check(context->lastBlockStart.revision == *revision);
  check(middleSlice->blockContext()->previousBlockStart == first);
  check(middleSlice->blockContext()->lastBlockStart == *last);
  check(middleSlice->blockContext()->lastBlockStart.revision == 1);
  check(!adapter->hasUnavailableImages() && resources.raster->usage().resident_bytes == initialPixels);
}

void coldPlaceholderAndCancellation() {
  Resources resources;
  auto empty = PortalsDocument::create(std::make_unique<Document>(), resources.root, resources.raster);
  check(empty.has_value());
  auto request = empty->source()->begin(1);
  auto source = empty->source();
  auto slice = worker([source, command = *request] {
    return source->load(command);
  });
  check(slice.has_value() && slice->fragments().empty() && slice->continuation().edge == SourceEdge::FINAL_END);
  std::stop_source cancellation;
  cancellation.request_stop();
  request = source->begin(1);
  auto cancelled = worker([source, command = *request, stop = cancellation.get_token()] {
    return source->load(command, stop);
  });
  check(!cancelled && cancelled.error() == SourceError::CANCELLED);
  const auto before = resources.raster->usage().resident_bytes;
  auto page = createPortalsPage({}, 0, resources.root, resources.raster);
  check(page.has_value());
  check(resources.raster->usage().resident_bytes == before);
}
} // namespace

void nativePlotBlocksPreserveKindAndSource() {
  constexpr bool enabled = READER_ENABLE_NATIVE_PLOTS != 0;
  constexpr std::string_view SUPPORTED = "y=1/(1+x^2)\nx=-6,6";

  for (const auto &[content, width, expectedImage] :
       std::array<std::tuple<std::string_view, int, bool>, 6>{{{SUPPORTED, 300, enabled},
                                                               {"y=sin(x)", 300, enabled},
                                                               {"y=cos(x)", 300, enabled},
                                                               {"y=1/(x-0.125)\nx=-2,2", 300, enabled},
                                                               {"y=unknown(x)", 300, false},
                                                               {SUPPORTED, 100, false}}}) {
    Resources resources;
    auto book = std::make_unique<Document>();
    book->format = BookFormat::MARKDOWN;
    Paragraph paragraph;
    paragraph.preformatted = true;
    paragraph.codeLanguage = "plot";
    paragraph.spans = {{std::string(content)}};
    book->blocks.emplace_back(std::move(paragraph));
    auto adapter = PortalsDocument::create(std::move(book), resources.root, resources.raster);
    check(adapter.has_value());
    auto presentation = adapter->presentation();
    presentation.graphicViewportWidth = width;
    presentation.graphicFontHeight = 24;
    check(adapter->setPresentation(presentation).has_value());
    auto source = adapter->source();
    auto load = [&] {
      auto request = source->begin(adapter->revision());
      check(request.has_value());

      return worker([source, command = *request] {
        return source->load(command);
      });
    };
    {
      auto page = load();
      check(page.has_value() && !page->fragments().empty());
      check(std::holds_alternative<MixedImageFragment>(page->fragments().front()) == expectedImage);
      if (expectedImage)
        check(std::get<MixedImageFragment>(page->fragments().front()).transparent_color ==
              presentation.palette.background);

      if (!expectedImage) {
        const auto *text = std::get_if<MixedTextFragment>(&page->fragments().front());
        check(text && text->bytes == content);
      }
    }

    if (expectedImage) {
      const auto pageOptions = MixedDocumentOptions{};
      const auto available = resources.root->options().maxBytes - resources.root->usage().bytes;
      check(available > pageOptions.pageBytes + pageOptions.envelopeBytes);
      auto pressure = resources.root->reserve({available - pageOptions.pageBytes - pageOptions.envelopeBytes});
      check(pressure.has_value());
      auto denied = load();
      check(!denied && denied.error() == SourceError::WOULD_BLOCK);
      pressure = std::unexpected(SourceError::CLOSED);
      auto retried = load();
      check(retried && !retried->fragments().empty() &&
            std::holds_alternative<MixedImageFragment>(retried->fragments().front()));
    }

    presentation.renderedBlocks = false;
    check(adapter->setPresentation(presentation).has_value());
    auto raw = load();
    check(raw && !raw->fragments().empty());
    const auto *text = std::get_if<MixedTextFragment>(&raw->fragments().front());
    check(text && text->bytes == content && !adapter->hasUnavailableImages());
  }
}

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout
      << "Reader SDK document contract tests\n"
         "Usage: reader_portals_document_tests [--native-graphics | --help]\n"
         "Default: all document contracts. --native-graphics: native fence, fallback and admission checks only.\n"
         "--help runs no checks. In-memory fixtures; stdout/stderr only; no UI or user state.\n"
         "Exit: 0 success/help, 1 check failure, 2 invalid arguments.\n";
    return 0;
  }
  const bool graphicsOnly = argc == 2 && std::string_view(argv[1]) == "--native-graphics";
  if (argc > 2 || (argc == 2 && !graphicsOnly)) {
    std::cerr << "Use --help for supported test modes.\n";
    return 2;
  }
  try {
#if READER_ENABLE_NATIVE_CHEMISTRY
    chemicalRingDefersAdmissionAfterText();
#endif
    chemicalBlocksPreserveCanonicalSource();
    nativePlotBlocksPreserveKindAndSource();
#if READER_ENABLE_NATIVE_MATH && READER_ENABLE_NATIVE_DIAGRAMS
    nativeRootPressureRetainsImageKind();
    unsupportedNativeDiagramsRemainSource();
    supportedExpandedNativeGraphicsRender();
    nativeGraphicBlocksPreserveCanonicalDocument();
    nativeFontRevisionsAreIndependent();
#endif
    if (graphicsOnly) {
      std::cout << "Reader native graphic document checks passed\n";
      return 0;
    }

    canonicalFragmentsAndLinks();
    linkIndexOrderAndStyledGroups();
    linkIndexAdmissionAndOwnerRetirement();
    typographyTraitsAdmissionAndRetirement();
    structuredBlockMetadata();
    structuredTableRanges();
    tableSemanticAnchorBoundaries();
    tableAdmissionScalarBoundaries();
    fb2SeparatorsKeepReadingPaper();
    codeBackgroundDistinguishesBlocksFromInline();
    literalTextBackgroundRequiresCodeEvidence();
    paletteRevision();
    tableHeaderStyles();
    boldSearchRemainsVisible();
    admittedAliasesAndFailure();
    failedAdoptionRetainsCreditThroughDestruction();
    hiddenImageAnchorsAndHeading();
    pageAdmissionAndOwnership();
    verticalTileReuse(false);
    verticalTileReuse(true);
    spreadAdmissionAndOwnership();
    unavailableImageKeepsItsKind();
    decoderAllocationFailureIsNotAnUnavailableImage();
    decoderCapacityRetainsItsTypedCause();
    sourcePagesDeferOffscreenImageDecoding();
    orderedContextDoesNotDecodeOffscreenImages();
    coldPlaceholderAndCancellation();
    std::cout << "Reader SDK document checks passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
