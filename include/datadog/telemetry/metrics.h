#pragma once

#include <cstdint>
#include <string>
#include <type_traits>

namespace datadog::telemetry {

namespace details {
enum class MetricType : char { counter, rate, distribution };
}

// A DDSketch protobuf message, as bytes.
using EncodedDDSketch = std::string;

// TODO: pre-compute hash?
template <details::MetricType T>
struct Metric final {
  // The type of the metric.
  static constexpr details::MetricType type = T;
  // Value type of a series: encoded sketch for a distribution,
  // integer for a count or a rate.
  using Value = std::conditional_t<T == details::MetricType::distribution,
                                   EncodedDDSketch, std::uint64_t>;
  // The name of the metric that will be published. A transformation occurs
  // based on the name and whether it is "common" or "language-specific" when
  // it is recorded.
  std::string name;
  // Namespace of the metric.
  std::string scope;
  // This affects the transformation of the metric name, where it can be a
  // common telemetry metric, or a language-specific metric that is prefixed
  // with the language name.
  bool common;
};

using Counter = Metric<details::MetricType::counter>;
using Rate = Metric<details::MetricType::rate>;
using Distribution = Metric<details::MetricType::distribution>;

}  // namespace datadog::telemetry
