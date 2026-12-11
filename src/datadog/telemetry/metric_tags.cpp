#include <datadog/telemetry/metric_tags.h>

#include <mutex>
#include <unordered_map>

#include "common/no_destructor.h"

namespace datadog::telemetry {
namespace {

// Id of every new string once the table is full.
constexpr std::uint16_t overflow_id = TagString::id_count - 1;

// The strings of TagString values. Id 0 is the empty string.
class StringTable {
 public:
  static StringTable& instance() {
    // The final flush can run after other statics are destroyed.
    static common::NoDestructor<StringTable> table;
    return *table;
  }

  std::uint16_t intern(tracing::StringView value);
  tracing::StringView get(std::uint16_t id);

 private:
  friend class common::NoDestructor<StringTable>;

  StringTable() { add(""); }
  std::uint16_t add(std::string value);

  std::mutex mutex_;
  std::unordered_map<std::string, std::uint16_t> ids_;
  // Views into map keys. Rehashing does not move the keys.
  std::vector<tracing::StringView> strings_;
};

}  // namespace

TagString::TagString(tracing::StringView value)
    : id_{StringTable::instance().intern(value)} {}

tracing::StringView TagString::value() const {
  return details::get_tag_string(id_);
}

namespace details {

tracing::StringView get_tag_string(std::uint64_t id) {
  return StringTable::instance().get(static_cast<std::uint16_t>(id));
}

std::vector<std::string> render_names(
    const std::string& name, const std::vector<std::string>& value_names) {
  std::vector<std::string> rendered;
  for (const std::string& value_name : value_names) {
    rendered.push_back(render_tag(name, value_name));
  }
  return rendered;
}

}  // namespace details

namespace {

std::uint16_t StringTable::intern(tracing::StringView value) {
  std::string key{value};
  std::lock_guard<std::mutex> lock{mutex_};
  if (const auto found = ids_.find(key); found != ids_.end()) {
    return found->second;
  }
  if (strings_.size() >= overflow_id) return overflow_id;
  return add(std::move(key));
}

tracing::StringView StringTable::get(std::uint16_t id) {
  if (id == overflow_id) return "overflow";
  std::lock_guard<std::mutex> lock{mutex_};
  return id < strings_.size() ? strings_[id] : tracing::StringView{};
}

// Expects a new value and the lock held, or the table under construction.
std::uint16_t StringTable::add(std::string value) {
  const auto id = static_cast<std::uint16_t>(strings_.size());
  const auto entry = ids_.emplace(std::move(value), id).first;
  try {
    strings_.emplace_back(entry->first.data(), entry->first.size());
  } catch (...) {
    ids_.erase(entry);
    throw;
  }
  return id;
}

}  // namespace

}  // namespace datadog::telemetry
