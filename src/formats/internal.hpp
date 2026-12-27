// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "code_styles.hpp"
#include "reader/document.hpp"
#include <array>
#include <functional>
#include <pugixml.hpp>
#include <span>

namespace reader::formats {
using Bytes = std::vector<std::uint8_t>;
using ResolveImage = std::function<std::string(std::string_view)>;
using ResolveStylesheet = std::function<std::string(std::string_view)>;
using ResolveLink = std::function<std::string(std::string_view)>;

// All callbacks and limits are used synchronously; no DOM or callback escapes.
struct MarkupOptions {
  CodeStyleLimits styles;
  std::size_t maxStyleSheets{64};
  std::size_t maxStyledNodes{500000};
  ResolveStylesheet stylesheet;
  bool inferRubyParagraphs{};
  std::string_view bookLanguage; // Immutable static registry storage, not a document view.
  bool fragmentLinksOnly{};
  ResolveLink link; ///< Optional resolver; absent uses internalTarget, empty result disables the link.
  std::size_t *sharedWorkRemaining{}; ///< Borrowed cumulative counter, exclusively accessed during this call.
};

MarkupOptions markupOptions(const Document &document, const Limits &limits);

// RFC 5646 interoperability-sized tag admission, before any owning per-paragraph copies.
inline constexpr std::size_t MAX_DECLARED_LANGUAGE_BYTES = 255;
// Returns a bounded borrowed tag; absent, oversized or unsupported syntax becomes unknown.
std::string_view declaredNaturalLanguage(std::string_view language) noexcept;

void requireSize(std::size_t size, std::size_t limit, std::string_view what);
Bytes readFile(const std::filesystem::path &path, const Limits &limits);
std::string localName(std::string_view name);
pugi::xml_node child(pugi::xml_node node, std::string_view name);
pugi::xml_node descendant(pugi::xml_node node, std::string_view name);
std::string nodeText(pugi::xml_node node);
void parseXml(pugi::xml_document &xml, std::span<const std::uint8_t> bytes, unsigned options = pugi::parse_default);
std::string resolvePath(std::string_view base, std::string_view uri);
std::string internalTarget(std::string_view base, std::string_view uri);
std::string targetDocumentPath(std::string_view target);
void appendNcx(pugi::xml_node navMap, Document &document, std::string_view base, const Limits &limits,
               unsigned depth = 0);
// Resolve URI fragments against complete owning anchors; never decodes an ID itself.
void resolveBookLinks(Document &document);
void retainResolvedContents(Document &document);
std::string inferMediaType(std::string_view name);
std::size_t documentTextBytes(const Document &document, std::size_t maximum);

// Partial paragraph style. Presence is independent from the numeric value.
struct AuthoredParagraphGeometry {
  ParagraphGeometry value;
  ParagraphGeometryPresence present;

  void overlay(const AuthoredParagraphGeometry &source);
};

// Synchronous builder: document and limits outlive it. The three-argument
// overload opts into retained output and paragraph-byte admission before growth.
class BlockWriter {
public:
  BlockWriter(Document &document, const Limits &limits);
  BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes);
  // The optional counter must outlive the writer and is exclusively accessed.
  BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes,
              std::size_t *sharedWorkRemaining);
  // Shared counters must outlive the writer and require exclusive access.
  BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes, std::size_t *sharedWorkRemaining,
              std::size_t *sharedOutputRemaining);
  void text(std::string_view text, const Span &style);
  void flush();
  // Emit a markup line while retaining owning paragraph presentation for its continuation.
  void lineBreak();
  void preserveWhitespace();
  /** @brief Emit one authored blank row without inventing a legacy block address. */
  void emptyLine();
  /** @brief Record ordinary emitted block indices for legacy FB2 position migration. */
  void recordLegacyBlocks();
  void image(std::string resource, std::string alternative);
  // Emit an inline illustration and restore its enclosing paragraph presentation.
  void inlineImage(std::string resource, std::string alternative);
  // Markup may collapse adjacent nonnegative margins before model publication;
  // other format callers keep additive spacing by default.
  void paragraph(unsigned heading, std::optional<Alignment> alignment, bool preformatted = false,
                 ParagraphGeometry geometry = {}, bool collapseMarkupMargins = false);
  // Owns the natural-language tag; input views are borrowed only during this call.
  void semantics(ParagraphRole role, ParagraphGeometryPresence authored = {}, std::string_view language = {});
  void codeRegion(std::size_t group, bool candidate, std::string_view language);
  std::size_t nextCodeGroup();
  void anchor(std::string target);
  void contents(std::string title, std::string target, unsigned depth);
  std::string generatedTarget();

private:
  struct Continuation {
    ParagraphRole role{};
    ParagraphGeometryPresence authored;
    ParagraphGeometry geometry;
    std::array<char, MAX_DECLARED_LANGUAGE_BYTES> language{};
    std::size_t languageSize{};
    unsigned heading{};
    std::optional<Alignment> alignment;
    bool collapseMargins{};
  };

  Continuation continuation() const;
  void restore(const Continuation &continuation);
  void reserveOutput(std::size_t bytes);
  void reserveText(std::size_t bytes);

  Document &document;
  const Limits &limits;
  Paragraph current;
  bool pendingSpace{};
  bool trackLegacyBlocks{};
  bool collapseMarkupMargins{};
  bool previousMarkupParagraph{};
  std::size_t codeGroups{};
  bool boundedOutput{};
  std::size_t maxParagraphBytes{};
  std::size_t paragraphBytes{};
  std::size_t outputBytes{};
  std::size_t languageBytes{};
  std::size_t *sharedWorkRemaining{};
  std::size_t *sharedOutputRemaining{};
};

void appendXml(pugi::xml_node node, BlockWriter &writer, const ResolveImage &image, Span style = {}, unsigned depth = 0,
               unsigned inheritedHeading = 0, unsigned sectionDepth = 0, bool includeContents = true,
               bool preserveEmptyLines = false, ParagraphRole inheritedRole = ParagraphRole::AUTO,
               std::string_view inheritedLanguage = {});
void appendHtml(std::span<const std::uint8_t> html, BlockWriter &writer, const ResolveImage &image,
                std::string_view base = {}, const MarkupOptions &options = {});
// chargeDecoded is a required synchronous callback, borrowed only for this call.
// It reserves decoded-content bytes exactly once before writer/image callbacks;
// any exception propagates and no callback or parsed-DOM reference is retained.
void appendXhtml(std::span<const std::uint8_t> bytes, BlockWriter &writer, const ResolveImage &image,
                 std::string_view base, const Limits &limits, const std::function<void(std::size_t)> &chargeDecoded,
                 const MarkupOptions &options = {});
Document loadStandaloneMarkup(const std::filesystem::path &path, std::span<const std::uint8_t> bytes, BookFormat format,
                              const LoadOptions &options, const Limits &limits);
Document loadFb2(std::span<const std::uint8_t> bytes, const Limits &limits);
Document loadArchive(Bytes bytes, BookFormat format, const Limits &limits);
Document loadOfficeBook(Bytes bytes, BookFormat format, const Limits &limits);
Document loadDoc(const Bytes &bytes, const Limits &limits);
Document loadChm(const std::filesystem::path &source, const Bytes &bytes, const Limits &limits);
Document loadRtf(std::span<const std::uint8_t> bytes, const Limits &limits);
Document loadMobi(std::span<const std::uint8_t> bytes, const Limits &limits);
} // namespace reader::formats
