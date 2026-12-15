// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include <reader/image.hpp>
#include <reader/portals_document.hpp>
#include <reader/syntax.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <portals/background.hpp>
#include <portals/worker_storage.hpp>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {
using namespace reader;
using namespace portals;
using namespace std::chrono_literals;

void check(bool value, std::source_location where = std::source_location::current()) {
  if (!value)
    throw std::runtime_error("Code-group integration check failed at line " + std::to_string(where.line()));
}

struct Resources {
  std::shared_ptr<SourceBudget> root;
  std::shared_ptr<RasterContext> raster;
  std::unique_ptr<BackgroundPool> pool;

  Resources() {
    auto budget = SourceBudget::create({.maxBytes = 64 * 1024 * 1024, .maxConsumers = 32});

    check(budget.has_value());
    root = *budget;
    RasterOptions options;

    options.budget = root;
    auto context = RasterContext::create(options);

    check(context.has_value());
    raster = std::make_shared<RasterContext>(std::move(*context));
    auto workers = BackgroundPool::create({.workers = 2, .pending = 8});

    check(workers.has_value());
    pool = std::move(*workers);
  }
};

ThemePalette palette() {
  auto value = resolveReaderTheme(ThemeMode::DARK);

  value.foreground = {201, 202, 203};
  value.codeColors[static_cast<std::size_t>(CodeToken::TEXT)] = {51, 52, 53};
  value.codeColors[static_cast<std::size_t>(CodeToken::COMMENT)] = {61, 62, 63};
  value.codeColors[static_cast<std::size_t>(CodeToken::STRING)] = {71, 72, 73};
  value.codeColors[static_cast<std::size_t>(CodeToken::NUMBER)] = {81, 82, 83};
  value.codeColors[static_cast<std::size_t>(CodeToken::KEYWORD)] = {121, 122, 123};
  value.codeColors[static_cast<std::size_t>(CodeToken::PROMPT)] = {131, 132, 133};
  value.codeColors[static_cast<std::size_t>(CodeToken::OUTPUT)] = {141, 142, 143};
  value.accent = {91, 92, 93};
  value.searchForeground = {101, 102, 103};
  value.searchBackground = {111, 112, 113};

  return value;
}

Paragraph code(std::size_t group, std::string text) {
  Paragraph result;

  result.preformatted = true;
  result.codeGroup = group;
  result.codeLanguage = "d";
  result.spans.push_back({std::move(text)});

  return result;
}

PortalsDocument admit(Resources &resources, std::unique_ptr<Document> document, SyntaxOptions options = {}) {
  prepareCodeHighlighting(*document, options);

  auto result = PortalsDocument::create(std::move(document), resources.root, resources.raster);

  check(result.has_value());
  auto presentation = result->presentation();

  presentation.palette = palette();
  check(result->setPresentation(presentation).has_value());

  return std::move(*result);
}

/** @brief Load through the real executor job extent required by worker storage. */
class LoadJob final : public BackgroundJob {
public:
  LoadJob(std::shared_ptr<MixedDocumentSource> source, MixedReadRequest request,
          std::promise<std::expected<MixedDocumentSlice, SourceError>> promise)
      : source_(std::move(source)), request_(std::move(request)), promise_(std::move(promise)) {
  }

  void run(std::stop_token stop) noexcept override {
    try {
      result_ = source_->load(request_, stop);
    } catch (...) {
      result_ = std::unexpected(SourceError::CALLBACK_FAILED);
    }
  }

  std::expected<void, AsyncError> publish() override {
    promise_.set_value(std::move(result_));
    return {};
  }

private:
  std::shared_ptr<MixedDocumentSource> source_;
  MixedReadRequest request_;
  std::promise<std::expected<MixedDocumentSlice, SourceError>> promise_;
  std::expected<MixedDocumentSlice, SourceError> result_;
};

std::expected<MixedDocumentSlice, SourceError>
load(Resources &resources, const std::shared_ptr<MixedDocumentSource> &source, MixedReadRequest request) {
  std::promise<std::expected<MixedDocumentSlice, SourceError>> promise;
  auto future = promise.get_future();
  std::unique_ptr<BackgroundJob> job = std::make_unique<LoadJob>(source, std::move(request), std::move(promise));
  auto ticket = resources.pool->submit(job);

  check(ticket.has_value());
  check(future.wait_for(10s) == std::future_status::ready);

  return future.get();
}

MixedReadRequest request(const std::shared_ptr<MixedDocumentSource> &source, std::uint64_t revision,
                         std::size_t block = 0, std::uint64_t offset = 0, MixedReadLimits limits = {}) {
  SourceAnchor start{SourceAnchorKind::CURSOR, {source->resource().identity, {block, offset}}, {}};
  auto result = source->begin(revision, start, {}, limits);

  check(result.has_value());

  return *result;
}

MixedDocumentSlice read(Resources &resources, PortalsDocument &adapter, std::size_t block = 0, std::uint64_t offset = 0,
                        MixedReadLimits limits = {}) {
  auto result = load(resources, adapter.source(), request(adapter.source(), adapter.revision(), block, offset, limits));

  check(result.has_value());

  return std::move(*result);
}

CellStyle styleAt(const MixedDocumentSlice &slice, std::size_t block, std::uint64_t byte) {
  for (const auto &fragment : slice.fragments()) {
    const auto *text = std::get_if<MixedTextFragment>(&fragment);

    if (!text || text->block.value != block + 1 || byte < text->offset || byte - text->offset >= text->bytes.size())
      continue;

    const auto local = static_cast<std::size_t>(byte - text->offset);

    for (const auto &span : text->spans)
      if (local >= span.begin && local < span.end)
        return span.style;

    return text->style;
  }

  throw std::runtime_error("Requested style byte was not in the finite page");
}

std::string blockBytes(const MixedDocumentSlice &slice, std::size_t block) {
  std::string result;

  for (const auto &fragment : slice.fragments())
    if (const auto *text = std::get_if<MixedTextFragment>(&fragment); text && text->block.value == block + 1)
      result += text->bytes;

  return result;
}

std::string documentBlockBytes(const Document &document, std::size_t block) {
  std::string result;

  for (const auto &span : std::get<Paragraph>(document.blocks[block]).spans)
    result += span.text;

  return result;
}

/** @brief Independent existing admission oracle; raw CR becomes one ASCII space. */
std::string admittedExpected(std::string_view raw) {
  std::string result(raw);

  std::replace(result.begin(), result.end(), '\r', ' ');
  check(result.size() == raw.size());
  check(std::count(result.begin(), result.end(), '\n') == std::count(raw.begin(), raw.end(), '\n'));
  check(std::count(result.begin(), result.end(), '\t') == std::count(raw.begin(), raw.end(), '\t'));

  return result;
}

/** @brief Finite synthetic-fixture diagnostic; never reads source files. */
std::string byteDescription(std::string_view text) {
  constexpr std::string_view DIGITS = "0123456789abcdef";
  std::string result = "length=" + std::to_string(text.size()) + " hex=";
  const auto count = std::min(text.size(), std::size_t{128});

  for (std::size_t index = 0; index < count; ++index) {
    const auto byte = static_cast<unsigned char>(text[index]);

    result.push_back(DIGITS[byte >> 4]);
    result.push_back(DIGITS[byte & 15]);
  }

  if (count != text.size())
    result += "...";

  return result;
}

void service(Resources &resources, PortalsDocument &adapter) {
  auto changed = adapter.serviceCode(*resources.pool);

  check(changed.has_value());

  if (*changed || adapter.presentation().syntaxEpoch != adapter.codeEpoch()) {
    auto presentation = adapter.presentation();

    presentation.syntaxEpoch = adapter.codeEpoch();
    check(adapter.setPresentation(presentation).has_value());
  }
}

MixedDocumentSlice waitForComment(Resources &resources, PortalsDocument &adapter, std::size_t block,
                                  std::uint64_t byte = 0) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    service(resources, adapter);
    auto page = read(resources, adapter, block, byte, {.maxTextBytes = 8192, .maxFragments = 1, .maxSpans = 16});

    if (styleAt(page, block, byte).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::COMMENT)] &&
        !adapter.codeStatus().refining)
      return page;

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  throw std::runtime_error("Source-qualified cross-paragraph comment did not become available");
}

void previewThenExactKeepsBookAndRebasesPresentation() {
  Resources resources;
  auto book = std::make_unique<Document>();
  const std::string second = "  continuation inside comment */ immutable n = 42;";

  book->format = BookFormat::MARKDOWN;
  book->blocks.emplace_back(code(1, "/* context starts in the preceding paragraph"));
  book->blocks.emplace_back(code(1, second));
  prepareCodeHighlighting(*book);

  check(std::get<Paragraph>(book->blocks[1]).codeProfile != nullptr);
  check(std::get<Paragraph>(book->blocks[1]).spans.size() == 1);
  check(std::get<Paragraph>(book->blocks[1]).spans[0].token == CodeToken::NONE);
  auto adapter = admit(resources, std::move(book));
  const auto identity = adapter.document().get();
  const auto oldRevision = adapter.revision();
  const auto mark = adapter.anchor(1);

  check(mark.has_value() && adapter.codeStatus().enabled);
  const auto preview = read(resources, adapter, 1, 0, {.maxFragments = 1});

  check(blockBytes(preview, 1) == second);
  check(styleAt(preview, 1, 0).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::TEXT)]);
  check(adapter.codeStatus().refining);
  auto oldRequest = request(adapter.source(), oldRevision, 1, 0, {.maxFragments = 1});
  const auto exact = waitForComment(resources, adapter, 1);

  check(blockBytes(exact, 1) == second);
  check(adapter.document().get() == identity && adapter.revision() > oldRevision);
  check(adapter.presentation().syntaxEpoch == adapter.codeEpoch());
  check(!adapter.codeStatus().error);
  const auto stale = load(resources, adapter.source(), oldRequest);

  check(!stale && stale.error() == SourceError::REVISION_CHANGED);
  const auto reveal = adapter.source()->begin(adapter.revision(), {}, *mark, {.maxFragments = 1});

  check(reveal.has_value());
  const auto remapped = load(resources, adapter.source(), *reveal);

  check(remapped.has_value() && remapped->revealedAnchor());
  check(remapped->revealedAnchor()->revision == adapter.revision());
  check(std::get<MixedTextPosition>(remapped->revealedAnchor()->position).byteOffset == 0);
  check(adapter.cancelCode().has_value());
}

void authoredLinkSearchPriorityAndOff() {
  Resources resources;
  auto book = std::make_unique<Document>();
  Paragraph listing = code(1, "immutable");

  listing.spans[0].authoredToken = CodeToken::STRING;
  listing.spans[0].bold = listing.spans[0].italic = true;
  listing.spans.push_back({" "});
  listing.spans.push_back({"target"});
  listing.spans.back().link = "#target";
  listing.spans.back().authoredToken = CodeToken::NUMBER;
  listing.spans.push_back({" = "});
  listing.spans.push_back({"42"});
  listing.spans.back().authoredToken = CodeToken::COMMENT;
  listing.spans.push_back({";"});
  book->blocks.emplace_back(std::move(listing));
  Paragraph target;

  target.spans.push_back({"destination"});
  book->blocks.emplace_back(std::move(target));
  book->anchors.emplace("#target", 1);
  auto adapter = admit(resources, std::move(book));
  auto presentation = adapter.presentation();

  presentation.selection = PortalsTextSelection{0, 19, 21};
  check(adapter.setPresentation(presentation).has_value());
  const auto checkStyles = [&](const MixedDocumentSlice &page) {
    const auto authored = styleAt(page, 0, 0);
    const auto linked = styleAt(page, 0, 10);
    const auto selected = styleAt(page, 0, 19);

    check(authored.foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::STRING)]);
    check(authored.bold && authored.italic);
    check(linked.foreground == palette().accent && linked.underline);
    check(selected.foreground == palette().searchForeground && selected.background == palette().searchBackground);
    check(selected.bold);
    bool linkSeen{};

    for (const auto &fragment : page.fragments())
      if (const auto *text = std::get_if<MixedTextFragment>(&fragment); text && text->block.value == 1)
        for (const auto &span : text->spans)
          if (span.link) {
            check(std::get<MixedTextPosition>(span.link->position).block.value == 2);
            linkSeen = true;
          }

    check(linkSeen && blockBytes(page, 0) == "immutable target = 42;");
  };

  checkStyles(read(resources, adapter));
  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    service(resources, adapter);

    if (!adapter.codeStatus().refining)
      break;

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  check(!adapter.codeStatus().refining && !adapter.codeStatus().error);
  checkStyles(read(resources, adapter));
  check(std::get<Paragraph>(adapter.document()->blocks[0]).spans[0].authoredToken == CodeToken::STRING);
  check(adapter.cancelCode().has_value());

  auto offBook = std::make_unique<Document>();
  auto offCode = code(1, "immutable n = 42;");

  offCode.spans[0].authoredToken = CodeToken::STRING;
  offBook->blocks.emplace_back(std::move(offCode));
  auto off = admit(resources, std::move(offBook), {.mode = SyntaxMode::OFF});

  check(!off.codeStatus().enabled && off.codeEpoch() == 0);
  const auto &retained = std::get<Paragraph>(off.document()->blocks[0]).spans[0];

  check(retained.authoredToken == CodeToken::STRING && retained.token == CodeToken::NONE);
  const auto plain = read(resources, off);

  check(styleAt(plain, 0, 0).foreground == palette().foreground);
  const auto serviced = off.serviceCode(*resources.pool);

  check(serviced.has_value() && !*serviced);
}

void boundedUtf8PagesAndLargeGroup() {
  Resources resources;
  auto book = std::make_unique<Document>();
  const std::string original = "immutable x = \"\xD0\x96\xF0\x9F\x98\x80\"; // \xCE\xB1\n";

  book->blocks.emplace_back(code(1, original));
  auto adapter = admit(resources, std::move(book));
  auto current =
    request(adapter.source(), adapter.revision(), 0, 0, {.maxTextBytes = 1, .maxFragments = 1, .maxSpans = 1});
  std::string actual;
  std::size_t pages{};

  for (;;) {
    const auto page = load(resources, adapter.source(), current);

    check(page.has_value());
    std::size_t copied{}, spans{};

    for (const auto &fragment : page->fragments()) {
      const auto &text = std::get<MixedTextFragment>(fragment);

      check(text.offset == actual.size());
      copied += text.bytes.size();
      spans += text.spans.size();
      actual += text.bytes;
    }

    check(copied <= 1 && spans <= 1 && ++pages <= original.size() + 1);

    if (page->continuation().edge == SourceEdge::FINAL_END)
      break;

    check(copied != 0);
    current.start = {SourceAnchorKind::CURSOR, page->continuation().next, {}};
  }

  check(actual == original);
  check(adapter.cancelCode().has_value());

  auto largeBook = std::make_unique<Document>();

  largeBook->blocks.emplace_back(code(2, "/*" + std::string(70000, 'a')));
  largeBook->blocks.emplace_back(code(2, std::string(70000, ' ') + "tail */ immutable n = 42;"));
  auto large = admit(resources, std::move(largeBook));

  check(large.codeStatus().enabled);
  check(std::get<Paragraph>(large.document()->blocks[0]).codeProfile != nullptr);
  check(std::get<Paragraph>(large.document()->blocks[1]).codeProfile != nullptr);
  const auto preview = read(resources, large, 1, 0, {.maxTextBytes = 8192, .maxFragments = 1, .maxSpans = 1});

  check(blockBytes(preview, 1) == std::string(8192, ' '));
  const auto exact = waitForComment(resources, large, 1, 70000);

  check(blockBytes(exact, 1).starts_with("tail */"));
  check(large.document()->blocks.size() == 2);
  check(std::get<Paragraph>(large.document()->blocks[0]).spans[0].text.size() == 70002);
  check(large.cancelCode().has_value());
}

struct HoldWorkers {
  std::mutex mutex;
  std::condition_variable_any changed;
  bool released{};
  std::atomic<bool> timedOut{};

  void release() noexcept {
    {
      std::lock_guard lock(mutex);

      released = true;
    }

    changed.notify_all();
  }
};

struct ReleaseWorkers {
  std::shared_ptr<HoldWorkers> gate;

  ~ReleaseWorkers() {
    gate->release();
  }
};

class HoldJob final : public BackgroundJob {
public:
  HoldJob(std::shared_ptr<HoldWorkers> gate, std::promise<void> entered)
      : gate_(std::move(gate)), entered_(std::move(entered)) {
  }

  void run(std::stop_token stop) noexcept override {
    try {
      entered_.set_value();
      std::unique_lock lock(gate_->mutex);

      if (!gate_->changed.wait_for(lock, stop, 5s,
                                   [&] {
                                     return gate_->released;
                                   }) &&
          !stop.stop_requested())
        gate_->timedOut = true;
    } catch (...) {
      gate_->timedOut = true;
    }
  }

  std::expected<void, AsyncError> publish() override {
    return {};
  }

private:
  std::shared_ptr<HoldWorkers> gate_;
  std::promise<void> entered_;
};

void copiedUiOwnersRetireWithoutJoiningOrUiArtifactDestruction() {
  Resources resources;
  auto book = std::make_unique<Document>();

  book->blocks.emplace_back(code(1, "/* prefix context"));
  book->blocks.emplace_back(code(1, "  still_comment */ immutable n = 42;"));
  std::optional<PortalsDocument> first(admit(resources, std::move(book)));
  std::optional<PortalsDocument> second(*first);
  auto source = first->source();
  const auto preview = read(resources, *first, 1, 0, {.maxFragments = 1});

  check(!blockBytes(preview, 1).empty());
  waitForComment(resources, *first, 1);
  first.reset();
  service(resources, *second);
  const auto working = read(resources, *second, 1, 0, {.maxFragments = 1});

  check(styleAt(working, 1, 0).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::COMMENT)]);
  const auto revision = second->revision();
  auto *storage = resources.pool->workerStorage();
  const auto retained = storage->stats();

  check(retained.chargedBytes > 0 && retained.slots == 1);
  auto gate = std::make_shared<HoldWorkers>();
  ReleaseWorkers releaseOnFailure{gate};
  std::array<BackgroundTicket, 2> tickets;

  for (std::size_t index = 0; index < tickets.size(); ++index) {
    std::promise<void> entered;
    auto future = entered.get_future();
    std::unique_ptr<BackgroundJob> job = std::make_unique<HoldJob>(gate, std::move(entered));
    auto accepted = resources.pool->submit(job);

    check(accepted.has_value());
    tickets[index] = std::move(*accepted);
    check(future.wait_for(5s) == std::future_status::ready);
  }

  // Both workers are held. Last UI-copy release must only mark retirement;
  // destroying/joining the heavy cache here would fail these finite gates.
  second.reset();
  check(!gate->timedOut);
  check(storage->stats().chargedBytes == retained.chargedBytes);
  check(storage->stats().slots == retained.slots);
  gate->release();

  const auto plain = load(resources, source, request(source, revision, 1, 0, {.maxFragments = 1}));

  check(plain.has_value());
  check(blockBytes(*plain, 1) == "  still_comment */ immutable n = 42;");
  check(styleAt(*plain, 1, 0).foreground == palette().foreground);
  const auto deadline = std::chrono::steady_clock::now() + 5s;

  while (storage->stats().slots && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(2ms);

  check(storage->stats().slots == 0 && storage->stats().chargedBytes == 0);
  check(!gate->timedOut);
}

/** @brief Compare actual mixed-provider styles with the existing finite adapter's roles. */
void checkLegacyRoles(const MixedDocumentSlice &page, const Document &legacy, std::size_t block) {
  const auto &paragraph = std::get<Paragraph>(legacy.blocks[block]);
  std::uint64_t offset{};

  for (const auto &span : paragraph.spans) {
    for (const auto byte : span.text) {
      if (span.token != CodeToken::NONE && byte != '\r' && byte != '\n')
        check(styleAt(page, block, offset).foreground == palette().codeColors[static_cast<std::size_t>(span.token)]);

      ++offset;
    }
  }
}

/** @brief Accept only a completed worker-storage artifact, never a failed/plain fallback. */
void waitForCodeArtifact(Resources &resources, PortalsDocument &adapter) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;

  do {
    service(resources, adapter);

    if (!adapter.codeStatus().refining) {
      check(!adapter.codeStatus().error);
      check(resources.pool->workerStorage()->stats().chargedBytes > 0);
      return;
    }

    std::this_thread::sleep_for(2ms);
  } while (std::chrono::steady_clock::now() < deadline);

  throw std::runtime_error("Transcript worker artifact did not complete");
}

void transcriptPromptOutputAndCrlfKeepFiniteCompatibility() {
  for (const auto variant : {0, 1, 2}) {
    Resources resources;
    auto book = std::make_unique<Document>();
    const bool crlf = variant == 1;
    std::string first = crlf ? ">>> print('\"\"\"')\r\n\"\"\"\r" : ">>> print('\"\"\"')\n\"\"\"";
    std::string second = crlf ? ">>> value = 42\r\n>>> value\r\n42\r\n" : ">>> value = 42\n>>> value\n42\n";

    if (variant == 2) {
      const std::string space = "\xc2\xa0";

      first = space + ">>>" + space + "print('\"\"\"')\n" + space + "\"\"\"";
      second = space + ">>>" + space + "value = 42\n>>> value\n42\n";
    }

    const auto expectedFirst = admittedExpected(first);
    const auto expectedSecond = admittedExpected(second);

    for (const auto &text : {first, second}) {
      auto paragraph = code(1, text);

      paragraph.codeLanguage.clear();
      book->blocks.emplace_back(std::move(paragraph));
    }

    auto legacy = std::async(std::launch::async, [document = *book]() mutable {
                    highlightCode(document);
                    return document;
                  }).get();
    auto adapter = admit(resources, std::move(book));
    const auto identity = adapter.document().get();
    const auto previewFirst = read(resources, adapter, 0, 0, {.maxFragments = 1, .maxSpans = 256});
    const auto previewSecond = read(resources, adapter, 1, 0, {.maxFragments = 1, .maxSpans = 256});

    if (blockBytes(previewFirst, 0) != expectedFirst || blockBytes(previewSecond, 1) != expectedSecond ||
        documentBlockBytes(*adapter.document(), 0) != expectedFirst ||
        documentBlockBytes(*adapter.document(), 1) != expectedSecond) {
      std::cerr << "Transcript variant=" << variant << " block0 raw " << byteDescription(first) << " expected "
                << byteDescription(expectedFirst) << " returned " << byteDescription(blockBytes(previewFirst, 0))
                << " admitted " << byteDescription(documentBlockBytes(*adapter.document(), 0)) << " block1 raw "
                << byteDescription(second) << " expected " << byteDescription(expectedSecond) << " returned "
                << byteDescription(blockBytes(previewSecond, 1)) << " admitted "
                << byteDescription(documentBlockBytes(*adapter.document(), 1)) << '\n';
    }

    check(documentBlockBytes(*adapter.document(), 0) == expectedFirst);
    check(documentBlockBytes(*adapter.document(), 1) == expectedSecond);
    check(blockBytes(previewFirst, 0) == expectedFirst && blockBytes(previewSecond, 1) == expectedSecond);
    checkLegacyRoles(previewFirst, legacy, 0);
    checkLegacyRoles(previewSecond, legacy, 1);
    check(styleAt(previewFirst, 0, first.find(">>>")).foreground ==
          palette().codeColors[static_cast<std::size_t>(CodeToken::PROMPT)]);
    const auto outputQuote = first.find('\n') + 1;

    check(styleAt(previewFirst, 0, outputQuote).foreground ==
          palette().codeColors[static_cast<std::size_t>(CodeToken::OUTPUT)]);
    check(styleAt(previewSecond, 1, second.find("42")).foreground ==
          palette().codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
    check(adapter.codeStatus().refining);
    waitForCodeArtifact(resources, adapter);
    const auto exactFirst = read(resources, adapter, 0, 0, {.maxFragments = 1, .maxSpans = 256});
    const auto exactSecond = read(resources, adapter, 1, 0, {.maxFragments = 1, .maxSpans = 256});

    check(adapter.document().get() == identity);
    check(documentBlockBytes(*adapter.document(), 0) == expectedFirst);
    check(documentBlockBytes(*adapter.document(), 1) == expectedSecond);
    check(blockBytes(exactFirst, 0) == expectedFirst && blockBytes(exactSecond, 1) == expectedSecond);
    checkLegacyRoles(exactFirst, legacy, 0);
    checkLegacyRoles(exactSecond, legacy, 1);

    // Partial output starts inside an existing transcript input line. Complete
    // group context must still mask the earlier triple-quote output line.
    const auto offset = second.find("42");
    const auto partial = read(resources, adapter, 1, offset, {.maxTextBytes = 2, .maxFragments = 1, .maxSpans = 1});

    check(blockBytes(partial, 1) == "42");
    check(styleAt(partial, 1, offset).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
    check(adapter.cancelCode().has_value());
  }
}

void ordinaryPythonLiteralNeverBecomesTranscript() {
  Resources resources;
  auto book = std::make_unique<Document>();
  const std::string text = "message = \"\"\"header\n>>> not a session\n... literal text\n\"\"\"\nprint(message)\n";
  auto paragraph = code(1, text);

  paragraph.codeLanguage = "python";
  book->blocks.emplace_back(std::move(paragraph));
  auto adapter = admit(resources, std::move(book));
  const auto promptLike = text.find(">>>");
  const auto preview = read(resources, adapter, 0, 0, {.maxFragments = 1, .maxSpans = 256});

  check(blockBytes(preview, 0) == text);
  check(styleAt(preview, 0, promptLike).foreground ==
        palette().codeColors[static_cast<std::size_t>(CodeToken::STRING)]);
  waitForCodeArtifact(resources, adapter);
  const auto exact = read(resources, adapter, 0, 0, {.maxFragments = 1, .maxSpans = 256});

  check(blockBytes(exact, 0) == text);
  check(styleAt(exact, 0, promptLike).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::STRING)]);
  check(adapter.cancelCode().has_value());
}

void longTranscriptPrefixesNeverAdmitRawExact() {
  for (const auto banner : {false, true}) {
    Resources resources;
    auto book = std::make_unique<Document>();
    const auto prefix = banner ? "Python 3." + std::string(20 * 1024, 'x') + "\n" : std::string(16384, ' ');
    const std::string commands = ">>> print('\"\"\"')\n\"\"\"\n>>> value = 42\n";
    const auto text = prefix + commands;
    auto paragraph = code(1, text);

    paragraph.codeLanguage = "python";
    book->blocks.emplace_back(std::move(paragraph));
    auto adapter = admit(resources, std::move(book));
    const auto begin = prefix.size();
    const auto outputQuote = begin + commands.find('\n') + 1;
    const auto number = begin + commands.find("42");
    const auto checkRoles = [&](const MixedDocumentSlice &page) {
      check(blockBytes(page, 0) == commands);
      check(styleAt(page, 0, begin).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::PROMPT)]);
      check(styleAt(page, 0, outputQuote).foreground ==
            palette().codeColors[static_cast<std::size_t>(CodeToken::OUTPUT)]);
      check(styleAt(page, 0, number).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
    };

    checkRoles(read(resources, adapter, 0, begin, {.maxFragments = 1, .maxSpans = 256}));
    waitForCodeArtifact(resources, adapter);
    checkRoles(read(resources, adapter, 0, begin, {.maxFragments = 1, .maxSpans = 256}));
    check(adapter.cancelCode().has_value());
  }
}

void transcriptOffAuthorAndOversizeStayHonest() {
  for (const auto mode : {SyntaxMode::OFF, SyntaxMode::AUTHOR}) {
    Resources resources;
    auto book = std::make_unique<Document>();
    auto paragraph = code(1, ">>> print('\"\"\"')\n\"\"\"\n>>> value = 42\n");

    paragraph.codeLanguage.clear();
    book->blocks.emplace_back(std::move(paragraph));
    auto adapter = admit(resources, std::move(book), {.mode = mode});
    const auto page = read(resources, adapter);

    check(!adapter.codeStatus().enabled);
    check(styleAt(page, 0, 0).foreground == palette().foreground);
    service(resources, adapter);
    check(!adapter.codeStatus().refining && !adapter.codeStatus().error);
    check(resources.pool->workerStorage()->stats().chargedBytes == 0);
  }

  Resources resources;
  auto book = std::make_unique<Document>();
  auto paragraph = code(1, ">>> value = 42\n" + std::string(128 * 1024, 'x'));

  paragraph.codeLanguage = "python";
  book->blocks.emplace_back(std::move(paragraph));
  auto adapter = admit(resources, std::move(book));
  const auto plain = read(resources, adapter, 0, 0, {.maxTextBytes = 64, .maxFragments = 1});

  check(styleAt(plain, 0, 0).foreground == palette().foreground);
  check(adapter.codeStatus().error == SourceError::PAGE_TOO_LARGE);
  service(resources, adapter);
  const auto stillPlain = read(resources, adapter, 0, 0, {.maxTextBytes = 64, .maxFragments = 1});

  check(styleAt(stillPlain, 0, 0).foreground == palette().foreground);
  check(!adapter.codeStatus().refining && adapter.codeStatus().error == SourceError::PAGE_TOO_LARGE);
  check(resources.pool->workerStorage()->stats().chargedBytes == 0);
  check(resources.pool->workerStorage()->stats().slots == 0);
  check(adapter.cancelCode().has_value());

  // Neither missing prompt text after a large whitespace prefix nor a partial
  // Python banner proves ordinary code. Both remain typed finite fallbacks.
  for (const auto banner : {false, true}) {
    Resources limited;
    auto ambiguous = std::make_unique<Document>();
    const auto prefix = banner ? "Python 3." + std::string(128 * 1024, 'x') + "\n" : std::string(128 * 1024, ' ');
    auto listing = code(1, prefix + ">>> value = 42\n");

    listing.codeLanguage = "python";
    ambiguous->blocks.emplace_back(std::move(listing));
    auto rejected = admit(limited, std::move(ambiguous));
    const auto page = read(limited, rejected, 0, prefix.size(), {.maxTextBytes = 64, .maxFragments = 1});

    check(styleAt(page, 0, prefix.size()).foreground == palette().foreground);
    service(limited, rejected);
    check(!rejected.codeStatus().refining && rejected.codeStatus().error == SourceError::PAGE_TOO_LARGE);
    check(limited.pool->workerStorage()->stats().chargedBytes == 0);
    check(limited.pool->workerStorage()->stats().slots == 0);
    check(rejected.cancelCode().has_value());
  }

  // Definite ordinary Python is still qualified through the generic engine,
  // even when one physical line exceeds the finite transcript limit.
  Resources ordinary;
  auto normal = std::make_unique<Document>();
  auto listing = code(1, "value = 42" + std::string(128 * 1024, ' '));

  listing.codeLanguage = "python";
  normal->blocks.emplace_back(std::move(listing));
  auto generic = admit(ordinary, std::move(normal));
  const auto preview = read(ordinary, generic, 0, 0, {.maxTextBytes = 16, .maxFragments = 1});

  check(styleAt(preview, 0, 8).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
  waitForCodeArtifact(ordinary, generic);
  const auto exact = read(ordinary, generic, 0, 0, {.maxTextBytes = 16, .maxFragments = 1});

  check(styleAt(exact, 0, 8).foreground == palette().codeColors[static_cast<std::size_t>(CodeToken::NUMBER)]);
  check(generic.cancelCode().has_value());
}
} // namespace

int main() try {
  previewThenExactKeepsBookAndRebasesPresentation();
  authoredLinkSearchPriorityAndOff();
  boundedUtf8PagesAndLargeGroup();
  copiedUiOwnersRetireWithoutJoiningOrUiArtifactDestruction();
  transcriptPromptOutputAndCrlfKeepFiniteCompatibility();
  ordinaryPythonLiteralNeverBecomesTranscript();
  longTranscriptPrefixesNeverAdmitRawExact();
  transcriptOffAuthorAndOversizeStayHonest();
  std::cout << "Code-group integration: 8 cases passed\n";

  return 0;
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';

  return 1;
}
