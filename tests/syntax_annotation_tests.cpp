// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/syntax_annotations.hpp"
#include <array>
#include <iostream>
#include <portals/text_annotations.hpp>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _MSC_VER
#  include <crtdbg.h>
#  include <cstdlib>
#endif

namespace {
using namespace reader;
using namespace portals;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

std::shared_ptr<SourceBudget> budget() {
  auto result = SourceBudget::create({16 * 1024 * 1024, 8, 2, 4});
  check(result.has_value(), "Cannot create annotation budget");
  return *result;
}

CodeAnnotationContext context() {
  auto resource = ModelResource::create();
  check(resource.has_value(), "Cannot create source identity");
  return {*resource, resource->identity, 1, 1};
}

void roleVocabulary() {
  std::vector<std::string_view> names;
  for (int value = 1; value <= static_cast<int>(CodeToken::DIFF_HEADER); ++value) {
    const auto token = static_cast<CodeToken>(value);
    const auto role = codeAnnotationRole(token);
    check(!role.key.empty() && role.fallback.has_value(), "Reader role lost identity or direct fallback");
    check(codeAnnotationToken(role.key) == token, "Reader rich role did not survive adaptation");
    for (const auto previous : names) {
      check(previous != role.key, "Different Reader roles collapsed to one common key");
    }
    names.push_back(role.key);
  }
  check(codeAnnotationRole(CodeToken::NONE).key.empty(), "NONE must mean no override");
  check(!codeAnnotationRole(static_cast<CodeToken>(-1)).fallback, "Invalid enum must not index role storage");
  check(codeAnnotationToken("another.extension") == CodeToken::NONE, "Unknown key became a Reader role");
  check(codeAnnotationRole(CodeToken::TYPE).fallback == SemanticRole::IDENTIFIER &&
          codeAnnotationRole(CodeToken::FUNCTION).fallback == SemanticRole::IDENTIFIER,
        "Direct fallback mapping changed");
}

CodeToken tokenAt(const TextAnnotations &result, std::size_t offset) {
  for (const auto &run : result.runs()) {
    if (run.byteOffset <= offset && offset - run.byteOffset < run.byteLength) {
      return codeAnnotationToken(result.roles()[run.role].key);
    }
  }
  return CodeToken::NONE;
}

void owningRegionAndQualifications() {
  auto root = budget();
  auto identity = context();
  std::string source = "@Dao\r\nfun main() { repeat(100_000) { println(\"世\xcc\x81\") } }";
  const auto original = source;
  auto result = annotateCodeRegion(source, "kt", identity, root);
  check(result.has_value(), "Kotlin region failed");
  check((*result)->snapshot()->text() == original, "Original CRLF/Unicode bytes were normalized");
  check((*result)->coverage().completed && (*result)->coverage().accuracy == DocumentSyntaxAccuracy::EXACT &&
          (*result)->coverage().byteLength == original.size(),
        "Finite lexical coverage was not finalized");
  const auto number = source.find("100_000");
  for (auto offset = number; offset < number + 7; ++offset) {
    check(tokenAt(**result, offset) == CodeToken::NUMBER, "Kotlin separator lost its number role");
  }
  check(root->usage().work == 0, "Finished synchronous lexer retained active work");
  source.assign("destroyed input");
  check((*result)->snapshot()->text() == original, "Result borrowed caller text");

  auto other = identity;
  ++other.region;
  auto next = annotateCodeRegion(original, "kotlin", other, root);
  check(next && (*next)->snapshot()->key() != (*result)->snapshot()->key(), "Different regions share a key");
  ++identity.revision;
  auto revision = annotateCodeRegion(original, "kotlin", identity, root);
  check(revision && (*revision)->snapshot()->key() != (*result)->snapshot()->key(),
        "Same bytes with a new content revision reused a key");

  auto slot = TextAnnotationSlot::create(root);
  check(slot.has_value(), "Cannot create publication slot");
  auto ticket = slot->request((*next)->snapshot());
  check(ticket.has_value(), "Cannot request second region");
  const auto mismatch = slot->publish(*ticket, (*next)->snapshot()->key(), *result);
  check(!mismatch, "Publication accepted another region's equally sized result");
  check(slot->publish(*ticket, (*next)->snapshot()->key(), *next).has_value(), "Qualified region failed to publish");
  check(slot->retire().has_value(), "Cannot retire reader view");
  check((*result)->snapshot()->text() == original, "View retirement invalidated a reusable immutable result");
}

void limitsCancellationAndValidation() {
  auto root = budget();
  const auto identity = context();
  const auto before = root->usage();
  std::stop_source cancelled;
  cancelled.request_stop();
  auto stopped = annotateCodeRegion("return 42;", "cpp", identity, root, {}, cancelled.get_token());
  check(!stopped && stopped.error() == SourceError::CANCELLED, "Precancelled job still ran");
  check(root->usage().bytes == before.bytes && root->usage().work == before.work,
        "Precancelled job reserved retained capacity");

  for (const auto invalid :
       {std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4)}) {
    auto result = annotateCodeRegion(invalid, "cpp", identity, root);
    check(!result && result.error() == SourceError::INVALID_ARGUMENT, "Malformed UTF8 reached the lexer");
  }
  auto unsupported = annotateCodeRegion("return 42;", "not-a-profile", identity, root);
  check(!unsupported && unsupported.error() == SourceError::INVALID_ARGUMENT, "Unknown profile silently claimed exact");

  CodeAnnotationOptions small;
  small.maxSourceBytes = 2;
  auto oversized = annotateCodeRegion("return 42;", "cpp", identity, root, small);
  check(!oversized && oversized.error() == SourceError::PAGE_TOO_LARGE, "Region limit was ignored");
  small = {};
  small.maxRuns = 1;
  auto dense = annotateCodeRegion("return 42;", "cpp", identity, root, small);
  check(!dense && dense.error() == SourceError::PAGE_TOO_LARGE, "Dense result bypassed its run limit");
  check(root->usage().bytes == before.bytes && root->usage().work == 0, "Failed results leaked admission");
}

void originalSpacesAndTranscript() {
  auto root = budget();
  const auto identity = context();
  const std::string source = "val\xc2\xa0"
                             "n = 100_000\r\nval text = \"世\"";
  auto result = annotateCodeRegion(source, "kotlin", identity, root);
  check(result && (*result)->snapshot()->text() == source, "NBSP lexer projection changed logical source");
  for (const auto &run : (*result)->runs()) {
    check((*result)->snapshot()->scalarBoundary(run.byteOffset) &&
            (*result)->snapshot()->scalarBoundary(run.byteOffset + run.byteLength),
          "Private lexer normalization split an original scalar");
  }
  auto transcript = annotateCodeRegion(">>> print(42)\n42\n", "python", identity, root);
  check(transcript.has_value(), "Python transcript failed");
  check(tokenAt(**transcript, 0) == CodeToken::PROMPT &&
          tokenAt(**transcript, std::string_view(">>> print(42)\n").size()) == CodeToken::OUTPUT,
        "Transcript roles were reduced to generic Portals roles");
  for (const std::string space : {"\xc2\xa0", "\xe2\x80\xaf"}) {
    const std::string sample = ">>>" + space + "print(42)\n42\n";
    auto normalized = annotateCodeRegion(sample, "python", identity, root);
    check(normalized && (*normalized)->snapshot()->text() == sample, "Transcript changed source spaces");
    check(tokenAt(**normalized, 0) == CodeToken::PROMPT &&
            tokenAt(**normalized, sample.find('\n') + 1) == CodeToken::OUTPUT,
          "NBSP transcript lost prompt/output semantics");
    Document document;
    Paragraph paragraph;
    paragraph.codeGroup = 1;
    paragraph.codeLanguage = "python";
    Span span;
    span.text = sample;
    paragraph.spans.push_back(std::move(span));
    document.blocks.emplace_back(std::move(paragraph));
    highlightCode(document);
    const auto &published = std::get<Paragraph>(document.blocks.front());
    std::string bytes;
    bool prompt{}, output{};
    for (const auto &part : published.spans) {
      bytes += part.text;
      prompt = prompt || part.token == CodeToken::PROMPT;
      output = output || part.token == CodeToken::OUTPUT;
    }
    check(bytes == sample && prompt && output, "Book pass changed NBSP transcript source or roles");
  }
}
} // namespace

int main() {
#ifdef _MSC_VER
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
  try {
    roleVocabulary();
    owningRegionAndQualifications();
    limitsCancellationAndValidation();
    originalSpacesAndTranscript();
    std::cout << "shared Reader annotations: ownership, roles, regions, Unicode and limits passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
