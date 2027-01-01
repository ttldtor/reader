// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <map>
#include <memory_resource>
#include <string_view>

namespace reader::formats::markdown {
/** Locate code spans before interpreting inline markup or table separators.
 * Call in ascending order, skipping each matched span. Only distinct widths
 * need storage. A failed search never rescans the rest of the line.
 */
class CodeSpans {
public:
  explicit CodeSpans(std::string_view text, std::pmr::memory_resource *memory = std::pmr::new_delete_resource())
      : text_(text), last_(memory) {
  }

  struct Match {
    std::size_t body;
    std::size_t close;
    std::size_t end;
  };

  Match scan(std::size_t start) {
    const auto body = runEnd(start);
    const auto width = body - start;
    if (last_.empty()) {
      // Inside a span even a backslash-prefixed raw run can close it.
      for (auto pos = start; pos != std::string_view::npos;) {
        const auto end = runEnd(pos);
        last_.insert_or_assign(end - pos, pos);
        pos = text_.find('\x60', end);
      }
    }

    const auto last = last_.find(width);
    if (last != last_.end() && last->second >= body) {
      for (auto pos = text_.find('\x60', body); pos != std::string_view::npos;) {
        const auto end = runEnd(pos);
        if (end - pos == width) {
          return {body, pos, end};
        }
        pos = text_.find('\x60', end);
      }
    }
    return {body, std::string_view::npos, body};
  }

private:
  std::size_t runEnd(std::size_t start) const {
    const auto end = text_.find_first_not_of('\x60', start);
    return end == std::string_view::npos ? text_.size() : end;
  }

  std::string_view text_;
  std::pmr::map<std::size_t, std::size_t> last_;
};
} // namespace reader::formats::markdown
