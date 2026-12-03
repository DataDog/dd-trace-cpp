#include <datadog/telemetry/metric_handle.h>

#include "log_binned_distribution.h"

namespace datadog::telemetry::details {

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

}  // namespace datadog::telemetry::details
