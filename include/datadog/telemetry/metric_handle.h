#pragma once

// Metrics registered once with all their tags. Tag schemas are defined in
// `metric_tags.h`.
//
// How the classes fit together (A --> B: A uses B; A -|> B: A derives from B):
//
//   MetricRegistry
//     | holds weak_ptr<MetricBase<Metric>>, one list per metric kind
//     | creates (counter(), rate(), distribution())
//     v
//   MetricHandle<Metric, Tags, Store> -|> MetricBase<Metric>
//     |  (CounterHandle, RateHandle,        | owns metric_, fixed_tags_
//     |   DistributionHandle)
//     | owns tag_codecs_: vector<TagCodecInfo>
//     |   each entry holds a codec, value count, and stride
//     |   EnumCodec, OptionalEnumCodec, StringCodec, OptionalStringCodec
//     |   derive from TagCodec<Tags>. String codecs use TagString.
//     | record(Tags, value)
//     | take_series()
//     v
//   Store
//     | SeriesIntegers<additive>   (Counter, Rate)
//     | SeriesSketches             (Distribution)
//     |   keeps a LogBinnedDistribution per series
//     v
//   SeriesId -> Value
//
// `test/telemetry/test_metric_handle.cpp` has examples.
//
// `Telemetry` does not collect these handles yet.

#include <datadog/telemetry/metric_tags.h>
#include <datadog/telemetry/metrics.h>

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace datadog::telemetry {

namespace details {

// One series of a metric: the metric, the series' tags and its value.
template <typename Metric>
struct MetricSeries {
  Metric metric;
  std::vector<std::string> tags;
  typename Metric::Value value;
};

class MetricRegistry;

// The integer of each series. Counters add recorded values (additive = true);
// rates replace the previous value (additive = false). Thread-safe.
template <bool additive>
class SeriesIntegers {
 public:
  using Value = std::uint64_t;

  void record(SeriesId series, std::uint64_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    Value& current = values_[series];
    current = additive ? current + value : value;
  }

  std::vector<std::pair<SeriesId, Value>> take() {
    std::unordered_map<SeriesId, Value> taken;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      taken.swap(values_);
    }
    return {taken.begin(), taken.end()};
  }

 private:
  std::mutex mutex_;
  std::unordered_map<SeriesId, Value> values_;
};

// The sketch of each series. Recording adds the value to it. Thread-safe.
class SeriesSketches {
 public:
  using Value = EncodedDDSketch;

  SeriesSketches();
  ~SeriesSketches();

  void record(SeriesId series, std::uint64_t value);
  std::vector<std::pair<SeriesId, Value>> take();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Everything about a metric handle that depends neither on its Tags type nor
// on how it stores its values.
template <typename Metric>
class MetricBase {
 public:
  // Removes the series recorded so far, and appends them to `series`.
  virtual void take_series(std::vector<MetricSeries<Metric>>& series) = 0;

 protected:
  // Handles are not deleted through MetricBase.
  ~MetricBase() = default;

  MetricBase(Metric metric, std::vector<std::string> fixed_tags)
      : metric_(std::move(metric)), fixed_tags_(std::move(fixed_tags)) {}

  const Metric& metric() const { return metric_; }
  const std::vector<std::string>& fixed_tags() const { return fixed_tags_; }

 private:
  Metric metric_;
  std::vector<std::string> fixed_tags_;
};

// A metric registered with all its tags. Only a `MetricRegistry` creates them.
// `Store` keeps the value of each series: `record()` combines a new value into
// it, and `take()` removes them. `record()` is thread-safe.
template <typename Metric, typename Tags, typename Store>
class MetricHandle final : public MetricBase<Metric> {
  static_assert(
      fits_in_series_id(static_cast<decltype(Tags::tag_fields())*>(nullptr)),
      "Too many combinations of tag values for a 64-bit SeriesId");
  static_assert(
      std::is_same_v<typename decltype(std::declval<Store&>()
                                           .take())::value_type::second_type,
                     typename Metric::Value>,
      "The store's values must have the metric's Value type");

 public:
  void record(const Tags& tags, std::uint64_t value) {
    if (const auto series = series_id(tags)) {
      store_.record(*series, value);
    }
  }

  void take_series(std::vector<MetricSeries<Metric>>& series) override {
    for (auto& [id, value] : store_.take()) {
      series.push_back({this->metric(), series_tags(id), std::move(value)});
    }
  }

 private:
  friend class MetricRegistry;

  struct TagCodecInfo {
    std::unique_ptr<const TagCodec<Tags>> codec;
    std::uint64_t value_count;
    // Number of combinations of the values of the tags after this one.
    std::uint64_t stride;
  };

  MetricHandle(Metric metric, std::vector<std::string> fixed_tags)
      : MetricHandle(std::move(metric), std::move(fixed_tags),
                     Tags::tag_fields()) {}

  template <typename... Fields>
  MetricHandle(Metric metric, std::vector<std::string> fixed_tags,
               std::tuple<Fields...> fields)
      : MetricBase<Metric>(std::move(metric), std::move(fixed_tags)),
        tag_codecs_(codecs(std::move(fields))) {}

  template <typename... Fields>
  static std::vector<TagCodecInfo> codecs(std::tuple<Fields...> fields) {
    std::vector<TagCodecInfo> codecs;
    codecs.reserve(sizeof...(Fields));
    std::apply(
        [&codecs](auto&... field) {
          (codecs.push_back({std::move(field.codec), field.value_count, 0}),
           ...);
        },
        fields);
    std::uint64_t stride = 1;
    for (std::size_t index = codecs.size(); index-- > 0;) {
      TagCodecInfo& codec = codecs[index];
      codec.stride = stride;
      stride *= codec.value_count;
    }
    return codecs;
  }

  // The series of `tags`. Empty if a value is out of range.
  tracing::Optional<SeriesId> series_id(const Tags& tags) const {
    SeriesId id = 0;
    for (const TagCodecInfo& tag : tag_codecs_) {
      const std::uint64_t value = tag.codec->read(tags);
      if (value >= tag.value_count) return tracing::nullopt;
      id += value * tag.stride;
    }
    return id;
  }

  // The fixed tags, then the tags of series `id` that are sent.
  std::vector<std::string> series_tags(SeriesId id) const {
    std::vector<std::string> tags = this->fixed_tags();
    for (const TagCodecInfo& tag : tag_codecs_) {
      const std::uint64_t value = id / tag.stride % tag.value_count;
      std::string rendered = tag.codec->render(value);
      if (!rendered.empty()) tags.push_back(std::move(rendered));
    }
    return tags;
  }

  std::vector<TagCodecInfo> tag_codecs_;
  Store store_;
};

}  // namespace details

// Recording a value adds it to the series' count.
template <typename Tags = details::NoTags>
using CounterHandle =
    details::MetricHandle<Counter, Tags,
                          details::SeriesIntegers</*additive=*/true>>;

// Recording a value replaces the series' rate.
template <typename Tags = details::NoTags>
using RateHandle =
    details::MetricHandle<Rate, Tags,
                          details::SeriesIntegers</*additive=*/false>>;

// Recording a value adds it to the series' sketch.
template <typename Tags = details::NoTags>
using DistributionHandle =
    details::MetricHandle<Distribution, Tags, details::SeriesSketches>;

namespace details {

// Creates metric handles, and takes the series of those still in use. The
// registry holds only weak references: a handle that its caller drops is
// forgotten, with the values it recorded since the last take. Creating and
// taking lock the registry; recording does not.
class MetricRegistry {
 public:
  template <typename Tags = NoTags>
  std::shared_ptr<CounterHandle<Tags>> counter(
      Counter metric, std::vector<std::string> fixed_tags = {}) {
    return add<CounterHandle<Tags>>(std::move(metric), std::move(fixed_tags));
  }

  template <typename Tags = NoTags>
  std::shared_ptr<RateHandle<Tags>> rate(
      Rate metric, std::vector<std::string> fixed_tags = {}) {
    return add<RateHandle<Tags>>(std::move(metric), std::move(fixed_tags));
  }

  template <typename Tags = NoTags>
  std::shared_ptr<DistributionHandle<Tags>> distribution(
      Distribution metric, std::vector<std::string> fixed_tags = {}) {
    return add<DistributionHandle<Tags>>(std::move(metric),
                                         std::move(fixed_tags));
  }

  // Removes and returns the series that the handles of `Metric` recorded
  // since the last call. Forgets the handles that were dropped.
  template <typename Metric>
  std::vector<MetricSeries<Metric>> take() {
    std::vector<MetricSeries<Metric>> series;
    std::lock_guard<std::mutex> lock(mutex_);
    auto& handles = std::get<Handles<Metric>>(handles_);
    for (const auto& weak_handle : handles) {
      if (const auto handle = weak_handle.lock()) handle->take_series(series);
    }
    handles.erase(std::remove_if(handles.begin(), handles.end(),
                                 [](const auto& weak_handle) {
                                   return weak_handle.expired();
                                 }),
                  handles.end());
    return series;
  }

 private:
  template <typename Metric>
  using Handles = std::vector<std::weak_ptr<details::MetricBase<Metric>>>;

  template <typename Handle, typename Metric>
  std::shared_ptr<Handle> add(Metric metric,
                              std::vector<std::string> fixed_tags) {
    std::shared_ptr<Handle> handle(
        new Handle(std::move(metric), std::move(fixed_tags)));
    std::lock_guard<std::mutex> lock(mutex_);
    std::get<Handles<Metric>>(handles_).push_back(handle);
    return handle;
  }

  std::mutex mutex_;
  std::tuple<Handles<Counter>, Handles<Rate>, Handles<Distribution>> handles_;
};

}  // namespace details
}  // namespace datadog::telemetry
