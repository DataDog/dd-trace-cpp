#include "tag_propagation.h"

#include <datadog/error.h>

#include <algorithm>
#include <cstddef>
#include <sstream>

#include "string_util.h"

namespace datadog {
namespace tracing {

// The following
// [eBNF](https://en.wikipedia.org/wiki/Extended_Backus%E2%80%93Naur_form)
// grammar describes the tag propagation encoding. The grammar was copied from
// [an internal design
// document](https://docs.google.com/document/d/1zeO6LGnvxk5XweObHAwJbK3SfK23z7jQzp7ozWJTa2A/edit#heading=h.yp07yuixga36).
//
//     tagset = ( tag, { ",", tag } ) | "";
//     tag = ( identifier - space or equal ), "=", identifier;
//     identifier = allowed characters, { allowed characters };
//     allowed characters = ( ? ASCII characters 32-126 ? - "," );
//     space or equal = " " | "=";
//
// That is, comma-separated "<key>=<value>" pairs.
//
// See `tag_propagation_test.cpp` for examples.
//

namespace {

// Insert into the specified `destination` a tag decoded from the specified
// `entry`. Return an `Error` if an error occurs.
Expected<void> decode_tag(
    std::vector<std::pair<std::string, std::string>>& destination,
    StringView entry) {
  const auto separator = std::find(entry.begin(), entry.end(), '=');
  if (separator == entry.end()) {
    std::string message;
    message += "invalid key=value pair for encoded tag: missing \"=\" in: ";
    append(message, entry);
    return Error{Error::MALFORMED_TRACE_TAGS, std::move(message)};
  }

  const StringView key = entry.substr(0, separator - entry.cbegin());
  const StringView value =
      entry.substr(separator - entry.cbegin() + 1,
                   separator - entry.cbegin() + entry.size());
  destination.emplace_back(std::string(key), std::string(value));

  return nullopt;
}

void append_tag(std::string& serialized_tags, StringView tag_key,
                StringView tag_value) {
  serialized_tags.append(tag_key.begin(), tag_key.end());
  serialized_tags += '=';
  serialized_tags.append(tag_value.begin(), tag_value.end());
}

}  // namespace

Expected<std::vector<std::pair<std::string, std::string>>> decode_tags(
    StringView header_value) {
  std::vector<std::pair<std::string, std::string>> tags;
  if (header_value.empty()) return tags;

  constexpr std::size_t max_initial_reserve = 16;
  const std::size_t comma_count = static_cast<std::size_t>(
      std::count(header_value.begin(), header_value.end(), ','));
  tags.reserve(std::min(comma_count + 1, max_initial_reserve));

  std::size_t beg = 0;
  while (beg < header_value.size()) {
    const std::size_t comma = header_value.find(',', beg);
    const std::size_t end =
        comma == StringView::npos ? header_value.size() : comma;
    auto result = decode_tag(tags, header_value.substr(beg, end - beg));
    if (auto* error = result.if_error()) {
      std::string prefix;
      prefix += "Error decoding trace tags \"";
      append(prefix, header_value);
      prefix += "\": ";
      return error->with_prefix(prefix);
    }

    if (comma == StringView::npos) {
      break;
    }
    beg = comma + 1;
  }

  return tags;
}

std::string encode_tags(
    const std::vector<std::pair<std::string, std::string>>& trace_tags) {
  std::string result;
  auto iter = trace_tags.begin();
  if (iter == trace_tags.end()) {
    return result;
  }

  std::size_t total_size = trace_tags.size() - 1;
  for (const auto& [key, value] : trace_tags) {
    total_size += key.size() + 1 + value.size();
  }
  result.reserve(total_size);

  append_tag(result, iter->first, iter->second);
  for (++iter; iter != trace_tags.end(); ++iter) {
    result += ',';
    append_tag(result, iter->first, iter->second);
  }

  return result;
}

}  // namespace tracing
}  // namespace datadog
