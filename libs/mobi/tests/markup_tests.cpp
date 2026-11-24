#include "detail.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace mobi;
using namespace mobi::detail;

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

Bytes ascii(std::string_view text) { return {text.begin(), text.end()}; }

Bytes read(const std::filesystem::path &path) {
  std::ifstream stream(path, std::ios::binary);

  if (!stream) {
    throw std::runtime_error("Cannot open markup fixture");
  }

  return {std::istreambuf_iterator<char>(stream), {}};
}

Book finish(std::string_view text, std::vector<RawAnchor> anchors = {}, std::vector<LinkRewrite> links = {},
            std::uint32_t encoding = 65001, Limits limits = {}) {
  Context context({}, limits);
  Draft draft;

  context.encoding = encoding;
  draft.sections.push_back({sectionId(0), ascii(text), std::move(anchors)});
  draft.links = std::move(links);

  return finalize(context, std::move(draft), {});
}

void reject(std::string_view text, RawAnchor anchor) {
  try {
    (void)finish(text, {std::move(anchor)});
  } catch (const Error &error) {
    require(error.code() == ErrorCode::INVALID_DATA, "Wrong anchor error category");

    return;
  }

  throw std::runtime_error("Unsafe anchor accepted");
}
void checkGlobalRewriteWork() {
  Limits limits;

  limits.maxWorkUnits = 60000;

  Context context({}, limits);
  Draft draft;

  for (std::size_t index = 0; index < 80; ++index) {
    const auto source = "position" + std::to_string(index);
    const auto markup = "<p><a href='" + source + "'>chapter text</a></p>";

    draft.sections.push_back({sectionId(index), ascii(markup), {}});
    draft.links.push_back({source, "1.xhtml#target"});
  }

  draft.sections[0].anchors.push_back({0, "target"});

  const auto book = finalize(context, std::move(draft), {});

  require(book.sections.size() == 80 &&
            book.sections.back().html.find("href=\"1.xhtml#target\"") != std::string::npos,
          "Global URI table work must not multiply by the section count");
}

void checkRenamedTargetBudget() {
  Limits limits;

  limits.maxMetadataBytes = 200;

  Context context({}, limits);
  Draft draft;

  draft.sections.push_back({sectionId(0), ascii("<p id='spot'>text</p>"), {{0, "spot"}}});

  for (unsigned index = 0; index < 100; ++index) {
    draft.links.push_back({"old" + std::to_string(index), "1.xhtml#spot"});
    draft.navigation.push_back({"chapter", "sections/1.xhtml#spot", 0});
  }

  try {
    (void)finalize(context, std::move(draft), {});
  } catch (const Error &error) {
    require(error.code() == ErrorCode::LIMIT_EXCEEDED,
            "Renamed target growth must report a metadata limit failure");
    return;
  }

  throw std::runtime_error("Repeated owning target growth bypassed metadata limit");
}

void checkEditRetentionBudget() {
  Limits limits;

  limits.maxExpandedBytes = 100;

  try {
    (void)finish("<a href='old'>link</a><img recindex='9'>", {}, {{"old", std::string(200, 'x')}}, 65001,
                 limits);
  } catch (const Error &error) {
    require(error.code() == ErrorCode::LIMIT_EXCEEDED,
            "An excessive retained edit must fail before the later missing-resource lookup");
    return;
  }

  throw std::runtime_error("Oversized retained edit was accepted");
}

} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2, "Expected fixture directory argument");

    checkGlobalRewriteWork();
    checkRenamedTargetBudget();
    checkEditRetentionBudget();

    const auto directory = std::filesystem::path(argv[1]);
    const auto original = parse(read(directory / "format-original.mobi"));
    const auto &html = original.sections.at(0).html;

    require(html.find("src=\"../resources/1.png\"") != std::string::npos, "Legacy recindex not normalized");
    require(html.find("id=\"mobi-note\"") != std::string::npos &&
              html.find("href=\"#mobi-note\"") != std::string::npos,
            "Authored note ID/link changed");

    const auto filepos = parse(read(directory / "format-filepos.mobi"));
    const auto &linked = filepos.sections.at(0).html;

    require(linked.find("filepos=") == std::string::npos &&
              linked.find("href=\"1.xhtml#mobi-filepos-") != std::string::npos,
            "Filepos link not normalized");
    require(linked.find("\"></span><p id=\"mobi-note\">") != std::string::npos,
            "Filepos target lost raw byte boundary");

    const auto tt = parse(read(directory / "format-tt.mobi"));

    require(tt.sections[0].html.find("<tt>") != std::string::npos, "TT markup was discarded");
    require(parse(read(directory / "format-kf8.azw3")).sections[0].html.find("../resources/1.png") !=
              std::string::npos,
            "kindle:embed resource not normalized");

    require(finish("abc<script>x</script>", {{1, "spot"}}).sections[0].html ==
              "a<span id=\"spot\"></span>bc<script>x</script>",
            "Anchor before later script moved forward");
    require(finish("<p title=\"a>b\">word</p>", {{12, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><p title=\"a>b\">word</p>",
            "Anchor injected inside quoted tag");
    require(finish("<!-- hidden -->text", {{7, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><!-- hidden -->text",
            "Anchor injected into comment");
    require(finish("<![CDATA[ <b>literal</b> ]]>", {{16, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><![CDATA[ <b>literal</b> ]]>",
            "Anchor injected into CDATA text");
    require(finish("<script>danger</script>", {{11, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><script>danger</script>",
            "Anchor injected into script raw text");
    require(finish("<title>caption</title>", {{10, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><title>caption</title>",
            "Anchor injected into title text");
    require(finish("<textarea>a<b</textarea>", {{13, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><textarea>a<b</textarea>",
            "Anchor injected into textarea raw text");
    require(finish("<p title=\"unfinished", {{15, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><p title=\"unfinished",
            "Anchor injected into malformed tag");
    require(finish("a&amp;b", {{3, "spot"}}).sections[0].html == "a<span id=\"spot\"></span>&amp;b",
            "Anchor split an entity");
    require(finish("caf\xe9<tt>x</tt>", {{4, "spot"}}, {}, 1252).sections[0].html ==
              "caf\xc3\xa9<span id=\"spot\"></span><tt>x</tt>",
            "CP1252 anchor used converted byte offset");

    require(finish("<a href='old' filepos='00001'>x</a>", {}, {{"filepos:00001", "1.xhtml#target"}})
                .sections[0]
                .html == "<a  href=\"1.xhtml#target\">x</a>",
            "Filepos produced duplicate href attributes");

    const std::string document =
      "<?xml version='1.0'?><html><head><title>Hidden</title></head><body><p>Visible</p></body></html>";
    const auto bodyContent = document.find("<body>") + 6;

    require(finish(document, {{0, "spot"}}).sections[0].html ==
              document.substr(0, bodyContent) + "<span id=\"spot\"></span>" + document.substr(bodyContent),
            "Prolog anchor was injected outside explicit body");
    require(finish(document, {{document.find("Hidden") + 1, "spot"}}).sections[0].html ==
              document.substr(0, bodyContent) + "<span id=\"spot\"></span>" + document.substr(bodyContent),
            "Head anchor was injected into hidden document structure");
    require(finish(document, {{document.find("Visible") + 1, "spot"}})
                .sections[0]
                .html.find("<p>V<span id=\"spot\"></span>isible</p>") != std::string::npos,
            "Valid body text anchor lost its exact raw offset");

    const std::string linkedLabel = "<a href='destination'>before target after</a>";

    require(finish(linkedLabel, {{linkedLabel.find("target"), "spot"}}).sections[0].html ==
              "<a href='destination'>before <span id=\"spot\"></span>target after</a>",
            "Generated target must not split an authored hyperlink");

    const std::string source = "kindle:pos:fid:0001:off:0000";
    const auto rewritten = finish("<a href='" + source + "' title='" + source + "' id='" + source + "'>" +
                                    source + "</a><!-- href='" + source + "' -->",
                                  {}, {{source, "2.xhtml#target"}})
                             .sections[0]
                             .html;

    require(rewritten == "<a href=\"2.xhtml#target\" title='" + source + "' id='" + source + "'>" + source +
                           "</a><!-- href='" + source + "' -->",
            "Link rewrite changed a non-URI attribute or literal body/comment text");
    require(finish("<a href='old'>x</a>", {}, {{"old", "x\"'&<>"}}).sections[0].html ==
              "<a href=\"x&quot;&#39;&amp;&lt;&gt;\">x</a>",
            "Rewritten URI was not escaped");
    reject("caf\xc3\xa9", {4, "spot"});
    require(finish("<p id='a&colon;b'>x</p>", {{0, "a:b"}}).sections[0].html ==
              "<span id=\"a:b-\"></span><p id='a&colon;b'>x</p>",
            "Common entity authored ID collision missed");
    require(finish("<p id='&#x73;pot'>x</p>", {{0, "spot"}}).sections[0].html ==
              "<span id=\"spot-\"></span><p id='&#x73;pot'>x</p>",
            "Hex numeric authored ID collision missed");
    require(finish("<p id='&#99999999999999999999999;'>x</p>", {{0, "spot"}}).sections[0].html ==
              "<span id=\"spot\"></span><p id='&#99999999999999999999999;'>x</p>",
            "Overflowing entity comparison changed authored markup");
    reject("abc", {4, "spot"});
    reject("abc", {1, "unsafe\"id"});
    require(finish("<p id='spot'>x</p>", {{0, "spot"}}).sections[0].html ==
              "<span id=\"spot-\"></span><p id='spot'>x</p>",
            "Generated anchor overwrote an authored ID");
    reject("\xc0\xaf", {0, "spot"});
    reject("\xed\xa0\x80", {0, "spot"});

    // The target belongs to section 2; finalization must not redirect it to section 1.
    Context context({}, {});
    Draft draft;

    draft.sections = {{sectionId(0), ascii("<a href='pos'>note</a>"), {}},
                      {sectionId(1), ascii("<p id='note'>note text</p>"), {{0, "note"}}}};
    draft.links = {{"pos", "2.xhtml#note"}};
    draft.navigation = {{"Note", "sections/2.xhtml#note", 1}};

    const auto book = finalize(context, std::move(draft), {});

    require(book.sections[0].html == "<a href=\"2.xhtml#note-\">note</a>" &&
              book.sections[1].html.starts_with("<span id=\"note-\"></span><p id='note'>") &&
              book.navigation[0].target == "sections/2.xhtml#note-",
            "Cross-section note target lost");

    std::cout << "markup: originals, byte anchors, attribute-only URI rewrites, notes and codepage "
                 "conversion passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << "markup: " << error.what() << '\n';

    return 1;
  }
}
