#pragma once

#include <datadog/telemetry/metric_handle.h>

#include <algorithm>

namespace datadog::telemetry::details {

template <typename Metric>
using metricSeriesVector = std::vector<MetricSeries<Metric>>;

// Registers metric handles, and takes the series of those still in use. The
// registry holds only weak references: a handle that its caller drops is
// forgotten, with the values it recorded since the last take. Registering and
// taking lock the registry; recording does not.
class MetricRegistry {
 public:
  template <typename Metric>
  void add(std::shared_ptr<MetricBase<Metric>> handle) {
    std::lock_guard<std::mutex> lock{mutex_};
    std::get<Handles<Metric>>(handles_).push_back(std::move(handle));
  }

  // Removes and returns the series that the handles of `Metric` recorded
  // since the last call. Forgets the handles that were dropped.
  template <typename Metric>
  metricSeriesVector<Metric> take() {
    metricSeriesVector<Metric> series;
    std::lock_guard<std::mutex> lock{mutex_};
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

  std::mutex mutex_;
  std::tuple<Handles<Counter>, Handles<Rate>, Handles<Distribution>> handles_;
};

}  // namespace datadog::telemetry::details
