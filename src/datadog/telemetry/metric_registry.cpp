#include <datadog/telemetry/metric_registry.h>

#include <algorithm>

namespace datadog::telemetry {

template <typename Metric>
std::vector<details::MetricSeries<Metric>> MetricRegistry::take() {
  std::vector<details::MetricSeries<Metric>> series;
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

template std::vector<details::MetricSeries<Counter>>
MetricRegistry::take<Counter>();
template std::vector<details::MetricSeries<Rate>> MetricRegistry::take<Rate>();
template std::vector<details::MetricSeries<Distribution>>
MetricRegistry::take<Distribution>();

}  // namespace datadog::telemetry
