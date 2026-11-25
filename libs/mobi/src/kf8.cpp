// Copyright (c) 2026 ttldtor.
// Copyright (c) 2022 John Factotum.
// SPDX-License-Identifier: BSL-1.0 AND MIT
// Adapted portions: see ../NOTICE.md and ../licenses/foliate-js-LICENSE.txt.

// KF8 reconstruction follows MIT-licensed foliate-js; see NOTICE.md.
#include "detail.hpp"

#include <algorithm>
#include <charconv>
#include <set>

namespace mobi::detail {
namespace {
struct Insertion {
  std::size_t offset{}, length{};
};

struct Fragment {
  std::uint32_t id{};
  std::size_t section{}, offset{}, length{}, insertion{};
};

struct SectionLayout {
  std::size_t source{}, skeleton{}, length{}, fragmentStart{}, fragmentEnd{};
  std::vector<Insertion> insertions;
};

// The format may carry additional values for known tags. They remain bounded
// and fully decoded by readIndex; reconstruction uses the documented prefix.
const std::vector<std::uint32_t> &requiredTag(const IndexEntry &entry, std::uint32_t tag, std::size_t size) {
  const auto found = entry.tags.find(tag);

  if (found == entry.tags.end() || found->second.size() < size) {
    throw Error(ErrorCode::INVALID_DATA, "Missing or malformed KF8 index tag");
  }

  return found->second;
}

const std::vector<std::uint32_t> *optionalTag(const IndexEntry &entry, std::uint32_t tag) {
  const auto found = entry.tags.find(tag);

  return found == entry.tags.end() || found->second.empty() ? nullptr : &found->second;
}

std::size_t decimalOffset(std::string_view value) {
  std::size_t result{};
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

  if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 fragment insertion offset");
  }

  return result;
}

std::size_t mainFlowEnd(Context &context) {
  const auto index = context.field(192);
  const auto declaredCount = context.field(196, 0);

  if (declaredCount == NO_RECORD || (declaredCount > 1 && index == NO_RECORD)) {
    throw Error(ErrorCode::INVALID_DATA, "Missing or invalid KF8 flow declaration");
  }

  // For a single flow KindleGen may retain the legacy first/last content
  // words here instead of an FDST pointer. A pointer-style declaration still
  // has to resolve to a valid FDST; malformed tables are never ignored.
  if (declaredCount == 1 && (index >> 16) == 1) {
    const auto lastContent = index & 0xffff;

    if (lastContent < std::max<std::size_t>(1, context.textRecords)) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 packed content range");
    }

    context.record(lastContent);

    return context.text.size();
  }

  if (index == NO_RECORD) {
    return context.text.size();
  }

  const auto record = context.record(index);
  const auto signature = slice(record, 0, 4);

  if (!std::equal(signature.begin(), signature.end(), std::string_view("FDST").begin())) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 FDST signature");
  }

  const auto headerLength = u32(record, 4);
  const auto count = u32(record, 8);

  if (headerLength != 12 || count == 0 || count > (record.size() - 12) / 8 ||
      (declaredCount != 0 && declaredCount != count)) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 FDST table size");
  }

  std::size_t previousEnd{};
  std::size_t mainEnd{};

  context.budget.addEntries(count);
  context.budget.addWork(count);

  for (std::size_t i = 0; i < count; ++i) {
    const auto start = u32(record, 12 + 8 * i);
    const auto end = u32(record, 16 + 8 * i);

    if (start != previousEnd || start > end || end > context.text.size()) {
      throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 flow range");
    }

    if (i == 0) {
      mainEnd = end;
    }

    previousEnd = end;
  }

  return mainEnd;
}

bool asciiEqual(std::string_view left, std::string_view right) {
  if (left.size() != right.size()) {
    return false;
  }

  for (std::size_t i = 0; i < left.size(); ++i) {
    const auto lower = [](unsigned char value) {
      return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
    };

    if (lower(left[i]) != lower(right[i])) {
      return false;
    }
  }

  return true;
}

bool whitespace(char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f';
}

std::uint32_t base32(std::string_view value) {
  std::uint32_t result{};

  if (value.empty()) {
    throw Error(ErrorCode::INVALID_DATA, "Empty KF8 position number");
  }

  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, 32);

  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 position number");
  }

  return result;
}

std::pair<std::uint32_t, std::uint32_t> parsePosition(std::string_view value) {
  constexpr std::string_view PREFIX = "kindle:pos:fid:";

  if (value.size() < PREFIX.size() || !asciiEqual(value.substr(0, PREFIX.size()), PREFIX)) {
    throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 position URI");
  }

  const auto separator = value.find(':', PREFIX.size());

  if (separator == std::string_view::npos || separator + 5 > value.size() ||
      !asciiEqual(value.substr(separator, 5), ":off:")) {
    throw Error(ErrorCode::INVALID_DATA, "Missing KF8 position offset");
  }

  return {base32(value.substr(PREFIX.size(), separator - PREFIX.size())), base32(value.substr(separator + 5))};
}

std::string relativeSection(std::size_t section) {
  return std::to_string(checkedAdd(section, 1)) + ".xhtml";
}

class Targets {
public:
  Targets(Context &context, Draft &draft, const std::map<std::uint32_t, Fragment> &fragments,
          const std::vector<SectionLayout> &layouts)
      : context_(context), draft_(draft), fragments_(fragments), layouts_(layouts) {
  }

  std::string resolve(std::uint32_t fid, std::uint32_t offset, bool canonical) {
    const auto found = fragments_.find(fid);

    if (found == fragments_.end() || offset > found->second.length) {
      throw Error(ErrorCode::INVALID_DATA, "KF8 position is outside its fragment");
    }

    const auto &fragment = found->second;
    const auto &layout = layouts_[fragment.section];
    const auto &firstInsertion = layout.insertions[fragment.insertion];
    std::size_t position = checkedAdd(firstInsertion.offset, offset);

    // Later insertions shift the byte containing this original fragment position.
    for (std::size_t i = fragment.insertion + 1; i < layout.insertions.size(); ++i) {
      context_.budget.addWork();

      if (layout.insertions[i].offset <= position) {
        position = checkedAdd(position, layout.insertions[i].length);
      }
    }

    auto &section = draft_.sections[fragment.section];

    if (position > section.bytes.size() ||
        (context_.encoding == 65001 && position < section.bytes.size() && (section.bytes[position] & 0xc0) == 0x80)) {
      throw Error(ErrorCode::INVALID_DATA, "KF8 position splits an encoded character");
    }

    const auto key = std::pair(fid, offset);
    auto cached = anchors_.find(key);

    if (cached == anchors_.end()) {
      auto id = "kf8-f" + std::to_string(fid) + "-o" + std::to_string(offset);

      context_.budget.addMetadata(checkedAdd(id.size(), sizeof(RawAnchor)));
      section.anchors.push_back({position, id});
      cached = anchors_.emplace(key, std::move(id)).first;
    }

    auto result = (canonical ? section.id : relativeSection(fragment.section)) + '#' + cached->second;

    context_.budget.addMetadata(result.size());

    return result;
  }

  std::string resolveSource(std::uint32_t source) {
    for (std::size_t i = 0; i < layouts_.size(); ++i) {
      const auto &layout = layouts_[i];
      const auto end = checkedAdd(layout.source, layout.length);

      context_.budget.addWork();

      if (source < layout.source || source >= end) {
        continue;
      }

      if (source >= checkedAdd(layout.source, layout.skeleton)) {
        for (const auto &[fid, fragment] : fragments_) {
          const auto start = checkedAdd(checkedAdd(layout.source, layout.skeleton), fragment.offset);

          context_.budget.addWork();

          if (fragment.section == i && source >= start && source - start < fragment.length) {
            return resolve(fid, static_cast<std::uint32_t>(source - start), true);
          }
        }

        throw Error(ErrorCode::INVALID_DATA, "KF8 navigation source is outside fragment payloads");
      }

      std::size_t position = source - layout.source;

      for (const auto &insertion : layout.insertions) {
        context_.budget.addWork();

        if (insertion.offset <= position) {
          position = checkedAdd(position, insertion.length);
        }
      }

      auto &section = draft_.sections[i];

      if (context_.encoding == 65001 && position < section.bytes.size() && (section.bytes[position] & 0xc0) == 0x80) {
        throw Error(ErrorCode::INVALID_DATA, "KF8 navigation source splits an encoded character");
      }

      auto id = "kf8-s" + std::to_string(i) + "-o" + std::to_string(source);

      if (sourceAnchors_.insert(source).second) {
        context_.budget.addMetadata(checkedAdd(id.size(), sizeof(RawAnchor)));
        section.anchors.push_back({position, id});
      }

      auto result = section.id + '#' + id;

      context_.budget.addMetadata(result.size());

      return result;
    }

    throw Error(ErrorCode::INVALID_DATA, "KF8 navigation source is outside section ranges");
  }

private:
  Context &context_;
  Draft &draft_;
  const std::map<std::uint32_t, Fragment> &fragments_;
  const std::vector<SectionLayout> &layouts_;
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::string> anchors_;
  std::set<std::uint32_t> sourceAnchors_;
};

void collectLinks(Context &context, Draft &draft, Targets &targets) {
  std::set<std::string, std::less<>> seen;

  for (const auto &section : draft.sections) {
    const std::string_view html(reinterpret_cast<const char *>(section.bytes.data()), section.bytes.size());
    std::size_t position{};

    context.budget.addWork(html.size());

    // A small attribute scanner is sufficient here; reconstruction never needs a DOM.
    while ((position = html.find('<', position)) != std::string_view::npos) {
      if (html.substr(position, 4) == "<!--") {
        const auto end = html.find("-->", position + 4);

        position = end == std::string_view::npos ? html.size() : end + 3;

        continue;
      }

      if (html.substr(position, 9) == "<![CDATA[") {
        const auto end = html.find("]]>", position + 9);

        position = end == std::string_view::npos ? html.size() : end + 3;

        continue;
      }

      ++position;

      if (position == html.size()) {
        break;
      }

      if (html[position] == '/' || html[position] == '!' || html[position] == '?') {
        const auto end = html.find('>', position);

        position = end == std::string_view::npos ? html.size() : end + 1;

        continue;
      }

      const auto tagStart = position;

      while (position < html.size() && !whitespace(html[position]) && html[position] != '>' && html[position] != '/') {
        ++position;
      }

      const auto tag = html.substr(tagStart, position - tagStart);

      while (position < html.size() && html[position] != '>') {
        while (position < html.size() && (whitespace(html[position]) || html[position] == '/')) {
          ++position;
        }

        const auto start = position;

        while (position < html.size() && !whitespace(html[position]) && html[position] != '=' &&
               html[position] != '>') {
          ++position;
        }

        const auto attribute = html.substr(start, position - start);

        while (position < html.size() && whitespace(html[position])) {
          ++position;
        }

        if (position == html.size() || html[position] != '=') {
          continue;
        }

        ++position;

        while (position < html.size() && whitespace(html[position])) {
          ++position;
        }

        const auto quote =
          position < html.size() && (html[position] == '\'' || html[position] == '"') ? html[position++] : '\0';

        const auto valueStart = position;

        while (position < html.size() &&
               (quote ? html[position] != quote : !whitespace(html[position]) && html[position] != '>')) {
          ++position;
        }

        const auto value = html.substr(valueStart, position - valueStart);

        if (quote && position < html.size()) {
          ++position;
        }

        if ((asciiEqual(attribute, "href") || asciiEqual(attribute, "xlink:href")) && value.size() >= 11 &&
            asciiEqual(value.substr(0, 11), "kindle:pos:")) {
          if (!seen.contains(value)) {
            context.budget.addMetadata(checkedAdd(checkedAdd(value.size(), value.size()), sizeof(LinkRewrite)));

            auto from = std::string(value);
            const auto [fid, offset] = parsePosition(value);
            auto to = targets.resolve(fid, offset, false);

            seen.insert(from);
            draft.links.push_back({std::move(from), std::move(to)});
          }
        }
      }

      if (position < html.size()) {
        ++position;
      }

      // Raw text and RCDATA may contain '<' and apparent position attributes.
      if (rawTextElement(tag)) {
        if (asciiEqual(tag, "plaintext")) {
          position = html.size();
        }

        while (position < html.size()) {
          const auto close = html.find("</", position);

          if (close == std::string_view::npos) {
            position = html.size();

            break;
          }

          if (html.size() - close >= tag.size() + 2 && asciiEqual(html.substr(close + 2, tag.size()), tag) &&
              (html.size() == close + 2 + tag.size() || whitespace(html[close + 2 + tag.size()]) ||
               html[close + 2 + tag.size()] == '>')) {
            position = close;

            break;
          }

          position = close + 2;
        }
      }
    }
  }
}

void appendScalar(std::string &output, std::uint32_t scalar) {
  if (scalar < 0x80) {
    output.push_back(static_cast<char>(scalar));
  } else if (scalar < 0x800) {
    output.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
    output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  } else if (scalar < 0x10000) {
    output.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
    output.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  } else {
    output.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
    output.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  }
}

std::string navigationLabel(Context &context, std::string_view label) {
  constexpr std::size_t MAX_ENTITY_LENGTH = 16;
  constexpr std::uint32_t REPLACEMENT_CHARACTER = 0xfffd;
  std::string result;

  // Every supported substitution is no larger than its source spelling.
  context.budget.addMetadata(label.size());
  result.reserve(label.size());

  for (std::size_t i = 0; i < label.size();) {
    context.budget.addWork();

    if (label[i] != '&') {
      result.push_back(label[i++]);

      continue;
    }

    const auto candidate = label.substr(i + 1, MAX_ENTITY_LENGTH);
    const auto end = candidate.find(';');

    if (end == std::string_view::npos) {
      result.push_back(label[i++]);

      continue;
    }

    const auto entity = candidate.substr(0, end);
    std::uint32_t scalar{};
    bool decoded = true;

    context.budget.addWork(entity.size());

    if (entity == "amp") {
      scalar = '&';
    } else if (entity == "lt") {
      scalar = '<';
    } else if (entity == "gt") {
      scalar = '>';
    } else if (entity == "quot") {
      scalar = '"';
    } else if (entity == "apos") {
      scalar = '\'';
    } else if (entity == "nbsp") {
      scalar = 0xa0;
    } else if (entity.starts_with('#')) {
      const bool hexadecimal = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');

      const auto digits = entity.substr(hexadecimal ? 2 : 1);
      const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), scalar, hexadecimal ? 16 : 10);

      decoded = !digits.empty() && parsed.ptr == digits.data() + digits.size() &&
                (parsed.ec == std::errc{} || parsed.ec == std::errc::result_out_of_range);

      // Invalid numeric scalars use U+FFFD; unknown names and malformed numbers
      // remain literal, with no dependency on a browser's HTML entity table.
      if (parsed.ec == std::errc::result_out_of_range || scalar == 0 || scalar > 0x10ffff ||
          (scalar >= 0xd800 && scalar <= 0xdfff)) {
        scalar = REPLACEMENT_CHARACTER;
      }
    } else {
      decoded = false;
    }

    if (decoded) {
      appendScalar(result, scalar);
      i += end + 2;
    } else {
      result.push_back(label[i++]);
    }
  }

  return result;
}

std::string indexLabel(Context &context, const IndexData &index, const IndexEntry &entry, std::uint32_t tag) {
  const auto values = optionalTag(entry, tag);

  if (values == nullptr || values->size() != 1) {
    throw Error(ErrorCode::INVALID_DATA, "Missing KF8 navigation label reference");
  }

  const auto label = index.strings.find(values->front());

  if (label == index.strings.end()) {
    throw Error(ErrorCode::INVALID_DATA, "KF8 navigation label is outside CNCX");
  }

  return navigationLabel(context, label->second);
}

void readNavigation(Context &context, Draft &draft, Targets &targets) {
  const auto ncx = context.field(244);

  if (ncx != NO_RECORD) {
    const auto index = readIndex(context, ncx);

    for (std::size_t i = 0; i < index.entries.size(); ++i) {
      const auto &entry = index.entries[i];
      std::string target;

      if (optionalTag(entry, 6) != nullptr) {
        const auto &position = requiredTag(entry, 6, 2);

        target = targets.resolve(position[0], position[1], true);
      } else {
        // Some authored NCX indexes retain absolute raw-text positions instead
        // of KF8 fid/off pairs. Resolve them through the same byte reconstruction.
        target = targets.resolveSource(requiredTag(entry, 1, 1).front());
      }
      std::size_t depth{};
      std::size_t current = i;
      auto parent = optionalTag(entry, 21);

      while (parent != nullptr) {
        if (parent->size() != 1) {
          throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 navigation parent");
        }

        if (parent->front() == NO_RECORD) {
          break;
        }

        current = parent->front();
        context.budget.addWork();
        ++depth;

        if (current >= index.entries.size() || current == i || depth > context.budget.limits.maxRecursionDepth ||
            depth >= index.entries.size()) {
          throw Error(depth > context.budget.limits.maxRecursionDepth ? ErrorCode::LIMIT_EXCEEDED
                                                                      : ErrorCode::INVALID_DATA,
                      "Invalid or excessive KF8 navigation ancestry");
        }

        parent = optionalTag(index.entries[current], 21);
      }

      if (optionalTag(entry, 21) == nullptr) {
        if (const auto level = optionalTag(entry, 4); level != nullptr) {
          if (level->size() != 1) {
            throw Error(ErrorCode::INVALID_DATA, "Invalid KF8 heading level");
          }

          depth = level->front();
        }
      }

      if (depth > context.budget.limits.maxRecursionDepth || depth > std::numeric_limits<unsigned>::max()) {
        throw Error(ErrorCode::LIMIT_EXCEEDED, "KF8 navigation depth limit exceeded");
      }

      context.budget.addMetadata(sizeof(NavigationEntry));
      draft.navigation.push_back(
        {indexLabel(context, index, entry, 3), std::move(target), static_cast<unsigned>(depth)});
    }
  }

  const auto guide = context.field(260);

  if (guide != NO_RECORD) {
    const auto index = readIndex(context, guide);

    for (const auto &entry : index.entries) {
      auto position = optionalTag(entry, 6);

      if (position == nullptr) {
        position = optionalTag(entry, 3);
      }

      if (position == nullptr || position->size() > 2) {
        throw Error(ErrorCode::INVALID_DATA, "Missing KF8 guide position");
      }

      context.budget.addMetadata(sizeof(NavigationEntry));
      draft.navigation.push_back({indexLabel(context, index, entry, 1),
                                  targets.resolve((*position)[0], position->size() == 2 ? (*position)[1] : 0, true),
                                  0});
    }
  }
}
} // namespace

Draft readKf8(Context &context) {
  const auto skeletonIndex = context.field(252);
  const auto fragmentIndex = context.field(248);

  if (skeletonIndex == NO_RECORD || fragmentIndex == NO_RECORD) {
    throw Error(ErrorCode::INVALID_DATA, "KF8 requires skeleton and fragment indexes");
  }

  const auto mainEnd = mainFlowEnd(context);
  const auto skeletons = readIndex(context, skeletonIndex);
  const auto fragments = readIndex(context, fragmentIndex);

  if (skeletons.entries.empty()) {
    throw Error(ErrorCode::INVALID_DATA, "KF8 skeleton index is empty");
  }

  if (skeletons.entries.size() > context.budget.limits.maxSections) {
    throw Error(ErrorCode::LIMIT_EXCEEDED, "KF8 section limit exceeded");
  }

  Draft result;
  std::vector<SectionLayout> layouts;
  std::map<std::uint32_t, Fragment> positions;
  std::vector<std::pair<std::size_t, std::size_t>> sourceRanges;
  std::size_t fragmentStart{};

  for (std::size_t i = 0; i < skeletons.entries.size(); ++i) {
    const auto &entry = skeletons.entries[i];
    const auto count = requiredTag(entry, 1, 1).front();
    const auto &range = requiredTag(entry, 6, 2);
    const auto fragmentEnd = checkedAdd(fragmentStart, count);

    if (fragmentEnd > fragments.entries.size()) {
      throw Error(ErrorCode::INVALID_DATA, "KF8 skeleton references missing fragments");
    }

    SectionLayout layout;
    std::vector<std::pair<std::size_t, std::size_t>> payloadRanges;

    layout.source = range[0];
    layout.skeleton = range[1];
    layout.length = layout.skeleton;
    layout.fragmentStart = fragmentStart;
    layout.fragmentEnd = fragmentEnd;

    for (std::size_t j = fragmentStart; j < fragmentEnd; ++j) {
      const auto &fragment = fragments.entries[j];
      const auto &payload = requiredTag(fragment, 6, 2);

      context.budget.addMetadata(sizeof(decltype(payloadRanges)::value_type));
      layout.length = checkedAdd(layout.length, payload[1]);
      payloadRanges.emplace_back(payload[0], checkedAdd(payload[0], payload[1]));
    }

    const auto sourceEnd = checkedAdd(layout.source, layout.length);

    if (sourceEnd > mainEnd) {
      throw Error(ErrorCode::INVALID_DATA, "KF8 skeleton payload exceeds main text flow");
    }

    std::sort(payloadRanges.begin(), payloadRanges.end(), [&](const auto &left, const auto &right) {
      context.budget.addWork();

      return left < right;
    });

    std::size_t payloadEnd{};

    for (const auto &[start, end] : payloadRanges) {
      if (start != payloadEnd) {
        throw Error(ErrorCode::INVALID_DATA, "Overlapping or missing KF8 fragment payload");
      }

      payloadEnd = end;
    }

    context.budget.addExpanded(layout.length);
    context.budget.addWork(layout.skeleton);
    context.budget.addMetadata(sizeof(SectionLayout) + sizeof(RawSection) + sizeof(decltype(sourceRanges)::value_type));
    sourceRanges.emplace_back(layout.source, sourceEnd);

    RawSection section;

    const auto skeleton = slice(context.text, layout.source, layout.skeleton);

    section.id = sectionId(i);

    context.budget.addMetadata(section.id.size());
    section.bytes.reserve(layout.length);
    section.bytes.assign(skeleton.begin(), skeleton.end());

    for (std::size_t j = fragmentStart; j < fragmentEnd; ++j) {
      const auto &fragment = fragments.entries[j];
      const auto fid = requiredTag(fragment, 4, 1).front();
      const auto &payload = requiredTag(fragment, 6, 2);
      const auto absoluteInsertion = decimalOffset(fragment.name);

      if (absoluteInsertion < layout.source || absoluteInsertion - layout.source > section.bytes.size()) {
        throw Error(ErrorCode::INVALID_DATA, "KF8 fragment insertion exceeds current skeleton");
      }

      const auto insertion = absoluteInsertion - layout.source;
      const auto bytes =
        slice(context.text, checkedAdd(checkedAdd(layout.source, layout.skeleton), payload[0]), payload[1]);

      context.budget.addWork(checkedAdd(section.bytes.size() - insertion, bytes.size()));
      context.budget.addMetadata(sizeof(Insertion) + sizeof(Fragment));

      if (!positions.emplace(fid, Fragment{fid, i, payload[0], payload[1], layout.insertions.size()}).second) {
        throw Error(ErrorCode::INVALID_DATA, "Duplicate KF8 fragment identifier");
      }

      layout.insertions.push_back({insertion, bytes.size()});
      section.bytes.insert(section.bytes.begin() + static_cast<std::ptrdiff_t>(insertion), bytes.begin(), bytes.end());
    }

    result.sections.push_back(std::move(section));
    layouts.push_back(std::move(layout));
    fragmentStart = fragmentEnd;
  }

  if (fragmentStart != fragments.entries.size()) {
    throw Error(ErrorCode::INVALID_DATA, "Unclaimed KF8 fragment index entries");
  }

  std::sort(sourceRanges.begin(), sourceRanges.end(), [&](const auto &left, const auto &right) {
    context.budget.addWork();

    return left < right;
  });

  for (std::size_t i = 1; i < sourceRanges.size(); ++i) {
    if (sourceRanges[i].first < sourceRanges[i - 1].second) {
      throw Error(ErrorCode::INVALID_DATA, "Overlapping KF8 skeleton source ranges");
    }
  }

  Targets targets(context, result, positions, layouts);

  collectLinks(context, result, targets);
  readNavigation(context, result, targets);

  return result;
}
} // namespace mobi::detail
