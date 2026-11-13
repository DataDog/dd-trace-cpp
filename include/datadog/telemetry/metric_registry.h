#pragma once

#include <datadog/telemetry/metric_handle.h>

namespace datadog::telemetry {

// Creates metric handles, and takes the series of those still in use. The
// registry holds only weak references: a handle that its caller drops is
// forgotten, with the values it recorded since the last take. Creating and
// taking lock the registry; recording does not.
class MetricRegistry {
 public:
  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> counter(
      Counter metric, std::vector<std::string> fixed_tags = {}) {
    return add<CounterHandle<Tags>>(std::move(metric), std::move(fixed_tags));
  }

  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> rate(
      Rate metric, std::vector<std::string> fixed_tags = {}) {
    return add<RateHandle<Tags>>(std::move(metric), std::move(fixed_tags));
  }

  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> distribution(
      Distribution metric, std::vector<std::string> fixed_tags = {}) {
    return add<DistributionHandle<Tags>>(std::move(metric),
                                         std::move(fixed_tags));
  }

  // Removes and returns the series that the handles of `Metric` recorded
  // since the last call. Forgets the handles that were dropped.
  template <typename Metric>
  std::vector<details::MetricSeries<Metric>> take();

 private:
  template <typename Metric>
  using Handles = std::vector<std::weak_ptr<details::MetricBase<Metric>>>;

  template <typename Handle, typename Metric>
  std::shared_ptr<MetricRecorder<typename Handle::Tags>> add(
      Metric metric, std::vector<std::string> fixed_tags) {
    std::shared_ptr<Handle> handle{
        new Handle{std::move(metric), std::move(fixed_tags)}};
    std::lock_guard<std::mutex> lock{mutex_};
    std::get<Handles<Metric>>(handles_).push_back(handle);
    return handle;
  }

  std::mutex mutex_;
  std::tuple<Handles<Counter>, Handles<Rate>, Handles<Distribution>> handles_;
};

class NoopMetricRegistry {
 public:
  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> counter(
      Counter, std::vector<std::string> = {}) const {
    return std::make_shared<details::NoopMetricRecorder<Tags>>();
  }

  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> rate(
      Rate, std::vector<std::string> = {}) const {
    return std::make_shared<details::NoopMetricRecorder<Tags>>();
  }

  template <typename Tags = details::NoTags>
  std::shared_ptr<MetricRecorder<Tags>> distribution(
      Distribution, std::vector<std::string> = {}) const {
    return std::make_shared<details::NoopMetricRecorder<Tags>>();
  }

  template <typename Metric>
  std::vector<details::MetricSeries<Metric>> take() const {
    return {};
  }
};

}  // namespace datadog::telemetry
