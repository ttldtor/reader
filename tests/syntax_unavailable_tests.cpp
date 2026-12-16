// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/syntax_annotations.hpp"
#include <iostream>
#include <portals/code_syntax.hpp>
#include <portals/text_annotations.hpp>
#ifdef _MSC_VER
#  include <crtdbg.h>
#  include <cstdlib>
#endif

// Dependency fault injection at the public shared-engine boundary.
namespace portals {
std::expected<CodeSyntaxProjection, CodeSyntaxFailure> previewCodeSyntax(std::span<const DecodedScalar>,
                                                                         std::shared_ptr<SourceBudget>,
                                                                         CodeSyntaxPreviewOptions,
                                                                         std::span<CodeSyntaxRun>, std::stop_token) {
  return std::unexpected(CodeSyntaxFailure{DocumentError{SourceError::UNSUPPORTED, {}, {}}});
}
} // namespace portals

int main() {
#ifdef _MSC_VER
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
  using namespace reader;
  using namespace portals;
  auto budget = SourceBudget::create();
  auto resource = ModelResource::create();
  if (!budget || !resource) {
    return 1;
  }
  const CodeAnnotationContext identity{*resource, resource->identity, 1, 1};
  auto result = annotateCodeRegion("return 42;", "cpp", identity, *budget);
  if (result || result.error() != SourceError::UNSUPPORTED) {
    std::cerr << "Unavailable lexer claimed exact lexical coverage\n";
    return 1;
  }
  Document book;
  Paragraph paragraph;
  paragraph.codeGroup = 1;
  paragraph.codeLanguage = "cpp";
  Span span;
  span.text = "return 42;";
  span.bold = true;
  paragraph.spans.push_back(std::move(span));
  book.blocks.emplace_back(std::move(paragraph));
  highlightCode(book);
  const auto &published = std::get<Paragraph>(book.blocks.front());
  if (!published.syntaxLanguage.empty() || published.spans.size() != 1 ||
      published.spans.front().text != "return 42;" || !published.spans.front().bold ||
      published.spans.front().token != CodeToken::NONE || (*budget)->usage().work != 0) {
    std::cerr << "Unavailable optional lexer lost authored plain presentation\n";
    return 1;
  }
  std::cout << "unavailable optional lexer: typed failure and plain fallback passed\n";
  return 0;
}
