#include <datadog/telemetry/metric_handle.h>

#include "common/leaked.h"
#include "log_binned_distribution.h"

namespace datadog::telemetry {
namespace {

// Id of every new string once the table is full.
constexpr std::uint16_t overflow_id = TagString::id_count - 1;

// The strings of TagString values. Id 0 is the empty string.
class StringTable {
 public:
  static StringTable& instance() {
    // The final flush can run after other statics are destroyed.
    static common::Leaked<StringTable> table;
    return *table;
  }

  std::uint16_t intern(tracing::StringView value);
  std::string get(std::uint16_t id);

 private:
  friend class common::Leaked<StringTable>;

  StringTable() { add(""); }
  std::uint16_t add(const std::string& value);

  std::mutex mutex_;
  std::vector<std::string> strings_;
  std::unordered_map<std::string, std::uint16_t> ids_;
};

}  // namespace

TagString::TagString(tracing::StringView value)
    : id_{StringTable::instance().intern(value)} {}

std::string TagString::value() const { return details::get_tag_string(id_); }

namespace details {

std::string get_tag_string(std::uint64_t id) {
  return StringTable::instance().get(static_cast<std::uint16_t>(id));
}

std::vector<std::string> render_names(
    const std::string& name, const std::vector<std::string>& value_names) {
  std::vector<std::string> rendered;
  for (const std::string& value_name : value_names) {
    rendered.push_back(name + ":" + value_name);
  }
  return rendered;
}

struct SeriesSketches::Impl {
  std::mutex mutex;
  std::unordered_map<SeriesId, LogBinnedDistribution> sketches;
};

SeriesSketches::SeriesSketches() : impl_{std::make_unique<Impl>()} {}

SeriesSketches::~SeriesSketches() = default;

void SeriesSketches::record(SeriesId series, std::uint64_t value) {
  std::lock_guard<std::mutex> lock{impl_->mutex};
  impl_->sketches[series].record(static_cast<double>(value));
}

std::vector<std::pair<SeriesId, EncodedDDSketch>> SeriesSketches::take() {
  std::unordered_map<SeriesId, LogBinnedDistribution> taken;
  {
    std::lock_guard<std::mutex> lock{impl_->mutex};
    taken.swap(impl_->sketches);
  }
  std::vector<std::pair<SeriesId, EncodedDDSketch>> encoded;
  for (const auto& [series, sketch] : taken) {
    encoded.emplace_back(series, sketch.encode_protobuf());
  }
  return encoded;
}

}  // namespace details

namespace {

std::uint16_t StringTable::intern(tracing::StringView value) {
  const std::string key{value};
  std::lock_guard<std::mutex> lock{mutex_};
  if (const auto found = ids_.find(key); found != ids_.end()) {
    return found->second;
  }
  if (strings_.size() >= overflow_id) return overflow_id;
  return add(key);
}

std::string StringTable::get(std::uint16_t id) {
  if (id == overflow_id) return "overflow";
  std::lock_guard<std::mutex> lock{mutex_};
  return id < strings_.size() ? strings_[id] : std::string{};
}

// Expects the lock to be held, or the table to be under construction.
std::uint16_t StringTable::add(const std::string& value) {
  const auto id = static_cast<std::uint16_t>(strings_.size());
  strings_.push_back(value);
  ids_.emplace(value, id);
  return id;
}

}  // namespace

}  // namespace datadog::telemetry
