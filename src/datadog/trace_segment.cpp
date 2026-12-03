#include <datadog/collector.h>
#include <datadog/dict_reader.h>
#include <datadog/dict_writer.h>
#include <datadog/error.h>
#include <datadog/http_client.h>
#include <datadog/injection_options.h>
#include <datadog/logger.h>
#include <datadog/optional.h>
#include <datadog/span_defaults.h>
#include <datadog/telemetry/metrics.h>
#include <datadog/telemetry/telemetry.h>
#include <datadog/trace_segment.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "config_manager.h"
#include "endpoint_inferral.h"
#include "hex.h"
#include "platform_util.h"
#include "sampling_util.h"
#include "span_data.h"
#include "span_sampler.h"
#include "tag_propagation.h"
#include "tags.h"
#include "telemetry_metrics.h"
#include "trace_sampler.h"
#include "w3c_propagation.h"

namespace datadog::tracing {

namespace {

struct Cache {
  static int process_id;

  static void recalculate_values() { process_id = get_process_id(); }

  Cache() {
    recalculate_values();
    at_fork_in_child(&recalculate_values);
  }
};

int Cache::process_id;

// `cache_singleton` exists solely to invoke `Cache`'s constructor.
// All data members are static, so use e.g. `Cache::process_id` instead of
// `cache_singleton.process_id`.
Cache cache_singleton;

// If the specified `encoded_trace_tags` is not longer than
// `tags_header_max_size`, set it as the "x-datadog-tags" header using `writer`.
// Return true if the encoded value is oversized.
bool inject_encoded_trace_tags(DictWriter& writer,
                               StringView encoded_trace_tags,
                               std::size_t tags_header_max_size,
                               Logger& logger) {
  if (encoded_trace_tags.size() > tags_header_max_size) {
    std::string message;
    message +=
        "Serialized x-datadog-tags header value is too large. The configured "
        "maximum size is ";
    message += std::to_string(tags_header_max_size);
    message += " bytes, but the encoded value is ";
    message += std::to_string(encoded_trace_tags.size());
    message += " bytes.";
    logger.log_error(message);
    return true;
  }

  if (!encoded_trace_tags.empty()) {
    writer.set("x-datadog-tags", encoded_trace_tags);
  }
  return false;
}

template <typename Integer>
void set_integer_header(DictWriter& writer, StringView key, Integer value) {
  std::array<char, 24> buffer;
  const auto [end, ec] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  assert(ec == std::errc());
  (void)ec;
  writer.set(key, StringView(buffer.data(),
                             static_cast<std::size_t>(end - buffer.data())));
}

void maybe_calculate_http_endpoint(HttpEndpointCalculationMode renaming_mode,
                                   SpanData& local_root) {
  // calculate http.endpoint if:
  // a) the feature is not disabled, and
  // b) the tag http.endpoint is not already set, and
  // c) http.url is set, and
  // d) http.route is not set or resource_renaming_mode is ALWAYS_CALCULATE
  if (renaming_mode == HttpEndpointCalculationMode::DISABLED ||
      local_root.tags.find(tags::http_endpoint) != local_root.tags.end()) {
    return;
  }
  auto http_url_tag = local_root.tags.find(tags::http_url);
  const bool should_calculate_endpoint =
      http_url_tag != local_root.tags.end() &&
      (renaming_mode == HttpEndpointCalculationMode::ALWAYS_CALCULATE ||
       local_root.tags.find(tags::http_route) == local_root.tags.end());

  if (should_calculate_endpoint) {
    Expected<HTTPClient::URL> url_result =
        HTTPClient::URL::parse(http_url_tag->second);
    if (url_result.has_value()) {
      const std::string& path = url_result->path;
      local_root.tags[tags::http_endpoint] =
          infer_endpoint(path.empty() ? "/" : path);
    }
  }
}

// If `local_root_tags` contains the `tags::internal::trace_source` tag,
// return its value; otherwise return `nullopt`.
Optional<std::string> find_trace_source_tag(
    const std::unordered_map<std::string, std::string>& local_root_tags) {
  const auto trace_source_tag_found =
      local_root_tags.find(tags::internal::trace_source);
  if (trace_source_tag_found == local_root_tags.cend()) {
    return nullopt;
  }
  return trace_source_tag_found->second;
}

// Convert rate to a fixed-point string with 6 decimal digits,
// stripping trailing zeros and a decimal point. Examples:
//   0.100000 -> "0.1"
//   0.123456789 -> "0.123456"
//   1.0 -> "1"
Optional<std::string> format_rate(double rate, Logger& logger) {
  constexpr int nb_decimal_digits = 6;
  std::array<char, nb_decimal_digits + 2> buf;
  char* const begin = buf.data();
  auto [end, error_code] =
      std::to_chars(begin, begin + buf.size(), rate, std::chars_format::fixed,
                    nb_decimal_digits);
  if (error_code != std::errc()) {
    logger.log_error("rate to string conversion failed: " +
                     std::make_error_code(error_code).message());
    return nullopt;
  }
  // strip trailing zeros and possibly the decimal point
  if (std::find(begin, end, '.') != end) {
    while ((end > begin) && (*(end - 1) == '0')) {
      --end;
    }
    if ((end > begin) && (*(end - 1) == '.')) {
      --end;
    }
  }
  return std::string(begin, end);
}

Optional<std::string> resolve_otel_tracestate_value(
    TraceID trace_id, const SamplingDecision& decision,
    const Optional<OtelTraceState>& inherited) {
  if (decision.origin != SamplingDecision::Origin::LOCAL) {
    return inherited ? sanitize_otel_tracestate(inherited->value) : nullopt;
  }

  const StringView raw =
      inherited ? StringView(inherited->value) : StringView{};
  const bool probability_sampling_is_unavailable_or_dropped =
      !decision.was_probability_sampled ||
      (*decision.was_probability_sampled && decision.priority <= 0);
  if (!decision.mechanism || !decision.configured_rate ||
      !is_probability_mechanism(*decision.mechanism) ||
      probability_sampling_is_unavailable_or_dropped) {
    return rewrite_otel_tracestate(raw, extract_otel_random_value(raw),
                                   nullopt);
  }

  constexpr std::uint64_t max_value = UINT64_C(1) << 56;
  std::uint64_t threshold = static_cast<std::uint64_t>(
      std::round((1.0 - decision.configured_rate->value()) *
                 static_cast<double>(max_value)));
  threshold = std::min(threshold, max_value - 1);

  std::uint64_t random_value = (~knuth_hash(trace_id.low)) >> 8;
  if (*decision.was_probability_sampled && random_value < threshold) {
    random_value = threshold;
  } else if (!*decision.was_probability_sampled && random_value >= threshold) {
    random_value = threshold == 0 ? 0 : threshold - 1;
  }

  return rewrite_otel_tracestate(raw, random_value, threshold);
}

Optional<OtelTraceState> resolve_otel_tracestate(
    TraceID trace_id, const SamplingDecision& decision,
    const Optional<OtelTraceState>& inherited) {
  Optional<std::string> resolved =
      resolve_otel_tracestate_value(trace_id, decision, inherited);
  if (!resolved) {
    return nullopt;
  }

  const bool otel_w3c_tracestate_is_unchanged =
      inherited && *resolved == inherited->value;
  constexpr std::size_t first_non_datadog_tracestate_position = 0;
  const std::size_t position = otel_w3c_tracestate_is_unchanged
                                   ? inherited->position
                                   : first_non_datadog_tracestate_position;
  return OtelTraceState{std::move(*resolved), position};
}

}  // anonymous namespace

TraceSegment::TraceSegment(
    const std::shared_ptr<Logger>& logger,
    const std::shared_ptr<Collector>& collector,
    const std::shared_ptr<TraceSampler>& trace_sampler,
    const std::shared_ptr<SpanSampler>& span_sampler,
    const std::shared_ptr<const SpanDefaults>& defaults,
    const std::shared_ptr<ConfigManager>& config_manager,
    const RuntimeID& runtime_id,
    const std::vector<PropagationStyle>& injection_styles,
    const Optional<std::string>& hostname, Optional<std::string> origin,
    std::size_t tags_header_max_size,
    std::vector<std::pair<std::string, std::string>> trace_tags,
    Optional<SamplingDecision> sampling_decision,
    Optional<OtelTraceState> otel_w3c_tracestate,
    Optional<std::string> additional_w3c_tracestate,
    Optional<std::string> additional_datadog_w3c_tracestate,
    std::unique_ptr<SpanData> local_root,
    HttpEndpointCalculationMode resource_renaming_mode,
    bool apm_tracing_enabled,
    std::shared_ptr<const std::string> encoded_trace_tags)
    : logger_(logger),
      collector_(collector),
      trace_sampler_(trace_sampler),
      span_sampler_(span_sampler),
      defaults_(defaults),
      runtime_id_(runtime_id),
      injection_styles_(injection_styles),
      hostname_(hostname),
      origin_(std::move(origin)),
      tags_header_max_size_(tags_header_max_size),
      trace_tags_(std::move(trace_tags)),
      num_finished_spans_(0),
      sampling_decision_(std::move(sampling_decision)),
      otel_w3c_tracestate_(std::move(otel_w3c_tracestate)),
      additional_w3c_tracestate_(std::move(additional_w3c_tracestate)),
      additional_datadog_w3c_tracestate_(
          std::move(additional_datadog_w3c_tracestate)),
      config_manager_(config_manager),
      resource_renaming_mode_(resource_renaming_mode),
      tracing_enabled_(apm_tracing_enabled),
      encoded_trace_tags_(std::move(encoded_trace_tags)) {
  assert(logger_);
  assert(collector_);
  assert(trace_sampler_);
  assert(span_sampler_);
  assert(defaults_);
  assert(config_manager_);

  register_span(std::move(local_root));
}

const SpanDefaults& TraceSegment::defaults() const { return *defaults_; }

const Optional<std::string>& TraceSegment::hostname() const {
  return hostname_;
}

const Optional<std::string>& TraceSegment::origin() const { return origin_; }

Optional<SamplingDecision> TraceSegment::sampling_decision() const {
  // `sampling_decision_` can change, so we need a lock.
  std::lock_guard<std::mutex> lock(mutex_);
  return sampling_decision_;
}

Optional<W3CLinkContext> TraceSegment::w3c_link_context(
    const SpanData& span) const {
  SamplingDecision sampling_decision;
  std::vector<std::pair<std::string, std::string>> trace_tags;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!sampling_decision_) {
      return nullopt;
    }
    sampling_decision = *sampling_decision_;
    trace_tags = trace_tags_;

    const Optional<std::string> trace_source_tag =
        find_trace_source_tag(spans_.front()->tags);
    if (trace_source_tag) {
      trace_tags.emplace_back(tags::internal::trace_source, *trace_source_tag);
    }
  }

  const Optional<OtelTraceState> resolved_otel_w3c_tracestate =
      resolve_otel_tracestate(span.trace_id, sampling_decision,
                              otel_w3c_tracestate_);
  return std::make_pair(
      encode_tracestate(span.span_id, sampling_decision.priority, origin_,
                        trace_tags, additional_datadog_w3c_tracestate_,
                        resolved_otel_w3c_tracestate,
                        additional_w3c_tracestate_),
      sampling_decision.priority > 0 ? 1u : 0u);
}

Logger& TraceSegment::logger() const { return *logger_; }

void TraceSegment::register_span(std::unique_ptr<SpanData> span) {
  telemetry::counter::increment(metrics::tracer::spans_created,
                                {"integration_name:datadog"});

  std::lock_guard<std::mutex> lock(mutex_);
  assert(spans_.empty() || num_finished_spans_ < spans_.size());
  spans_.emplace_back(std::move(span));
}

void TraceSegment::span_finished() {
  {
    telemetry::counter::increment(metrics::tracer::spans_finished,
                                  {"integration_name:datadog"});
    std::lock_guard<std::mutex> lock(mutex_);
    ++num_finished_spans_;
    assert(num_finished_spans_ <= spans_.size());
    if (num_finished_spans_ < spans_.size()) {
      return;
    }
  }

  telemetry::counter::increment(metrics::tracer::trace_chunks_enqueued);

  // We don't need the lock anymore. There's nobody left to call our methods.
  // On the other hand, there's nobody left to contend for the mutex, so it
  // doesn't make any difference.
  make_sampling_decision_if_null();
  assert(sampling_decision_);

  // All of our spans are finished. Run the span sampler, finalize the spans,
  // and then send the spans to the collector.
  if (sampling_decision_->priority <= 0) {
    telemetry::counter::increment(metrics::tracer::trace_chunks_dropped,
                                  {"reason:p0_drop"});
    // Span sampling happens when the trace is dropped.
    for (const auto& span_ptr : spans_) {
      SpanData& span = *span_ptr;
      auto* rule = span_sampler_->match(span);
      if (!rule) {
        continue;
      }
      const SamplingDecision decision = rule->decide(span);
      if (decision.priority <= 0) {
        telemetry::counter::increment(metrics::tracer::spans_dropped,
                                      {"reason:p0_drop"});
        continue;
      }

      span.numeric_tags[tags::internal::span_sampling_mechanism] =
          *decision.mechanism;
      span.numeric_tags[tags::internal::span_sampling_rule_rate] =
          *decision.configured_rate;
      if (decision.limiter_max_per_second) {
        span.numeric_tags[tags::internal::span_sampling_limit] =
            *decision.limiter_max_per_second;
      }
    }
  }

  const SamplingDecision& decision = *sampling_decision_;

  auto& local_root = *spans_.front();
  local_root.tags.insert(trace_tags_.begin(), trace_tags_.end());
  local_root.numeric_tags[tags::internal::sampling_priority] =
      decision.priority;
  if (hostname_) {
    local_root.tags[tags::internal::hostname] = *hostname_;
  }
  // Mark the chunk as sent in Datadog format, not OTLP. One per chunk.
  local_root.tags[tags::internal::sdk_otlp_export] = "false";
  if (decision.origin == SamplingDecision::Origin::LOCAL) {
    if (decision.mechanism == int(SamplingMechanism::AGENT_RATE) ||
        decision.mechanism == int(SamplingMechanism::DEFAULT)) {
      local_root.numeric_tags[tags::internal::agent_sample_rate] =
          *decision.configured_rate;
    } else if (decision.mechanism == int(SamplingMechanism::RULE) ||
               decision.mechanism == int(SamplingMechanism::REMOTE_RULE) ||
               decision.mechanism ==
                   int(SamplingMechanism::REMOTE_ADAPTIVE_RULE)) {
      local_root.numeric_tags[tags::internal::rule_sample_rate] =
          *decision.configured_rate;
      if (decision.limiter_effective_rate) {
        local_root.numeric_tags[tags::internal::rule_limiter_sample_rate] =
            *decision.limiter_effective_rate;
      }
    }
  }

  // Some tags are repeated on all spans.
  for (const auto& span_ptr : spans_) {
    SpanData& span = *span_ptr;
    if (!tracing_enabled_) {
      span.numeric_tags[tags::internal::apm_enabled] = 0;
    }
    if (origin_) {
      span.tags[tags::internal::origin] = *origin_;
    }
    span.numeric_tags[tags::internal::process_id] = Cache::process_id;
    span.tags[tags::internal::language] = "cpp";
    span.tags[tags::internal::runtime_id] = runtime_id_.string();
  }

  maybe_calculate_http_endpoint(resource_renaming_mode_, local_root);

  if (config_manager_->report_traces()) {
    telemetry::distribution::add(metrics::tracer::trace_chunk_size,
                                 spans_.size());

    telemetry::counter::increment(metrics::tracer::trace_chunks_sent);
    const auto result = collector_->send(std::move(spans_), trace_sampler_);
    if (auto* error = result.if_error()) {
      logger_->log_error(
          error->with_prefix("Error sending spans to collector: "));
    }
  }

  telemetry::counter::increment(metrics::tracer::trace_segments_closed);
}

void TraceSegment::override_sampling_priority(SamplingPriority priority) {
  override_sampling_priority(static_cast<int>(priority));
}

void TraceSegment::override_sampling_priority(int priority) {
  SamplingDecision decision;
  decision.priority = priority;
  decision.mechanism = int(SamplingMechanism::MANUAL);
  decision.origin = SamplingDecision::Origin::LOCAL;

  std::lock_guard<std::mutex> lock(mutex_);
  sampling_decision_ = decision;
  update_decision_maker_trace_tag();
}

void TraceSegment::make_sampling_decision_if_null() {
  // Depending on the context, `mutex_` might need already to be locked.

  if (sampling_decision_) {
    return;
  }

  const SpanData& local_root = *spans_.front();
  sampling_decision_ = trace_sampler_->decide(local_root);

  update_decision_maker_trace_tag();

  // Only set ksr when the sampling mechanism is explicit.
  // The DEFAULT mechanism means we haven't received any configuration from the
  // agent yet, so ksr would be meaningless.
  if (sampling_decision_->mechanism &&
      (*sampling_decision_->mechanism != int(SamplingMechanism::DEFAULT))) {
    const Optional<std::string> rate_string =
        format_rate(*sampling_decision_->configured_rate, *logger_);
    if (!rate_string) {
      return;
    }
    trace_tags_.emplace_back(tags::internal::ksr, *rate_string);
    encoded_trace_tags_.reset();
  }
}

void TraceSegment::update_decision_maker_trace_tag() {
  // Depending on the context, `mutex_` might need already to be locked.

  assert(sampling_decision_);

  // Note that `found` might be erased below (in case you refactor this code).
  const auto found = std::find_if(
      trace_tags_.begin(), trace_tags_.end(), [](const auto& entry) {
        return entry.first == tags::internal::decision_maker;
      });

  if (sampling_decision_->priority <= 0) {
    if (found != trace_tags_.end()) {
      trace_tags_.erase(found);
      encoded_trace_tags_.reset();
    }
    return;
  }

  // Note that `value` is moved-from below (in case you refactor this code).
  auto value = "-" + std::to_string(*sampling_decision_->mechanism);
  if (found == trace_tags_.end()) {
    trace_tags_.emplace_back(tags::internal::decision_maker, std::move(value));
  } else {
    found->second = std::move(value);
  }
  encoded_trace_tags_.reset();
}

bool TraceSegment::inject(DictWriter& writer, const SpanData& span) {
  return inject(writer, span, InjectionOptions{});
}

bool TraceSegment::inject(DictWriter& writer, const SpanData& span,
                          const InjectionOptions&) {
  // If the only injection style is `NONE`, then don't do anything.
  if (injection_styles_.size() == 1 &&
      injection_styles_[0] == PropagationStyle::NONE) {
    return true;
  }

  // The sampling priority can change (it can be overridden on another thread),
  // and trace tags might change when that happens ("_dd.p.dm").
  // So, we lock here, make a sampling decision if necessary, and then snapshot
  // the decision and either the cached encoded tags or the tag vector before
  // unlocking.
  SamplingDecision sampling_decision;
  std::shared_ptr<const std::string> cached_encoded_trace_tags;
  std::vector<std::pair<std::string, std::string>> trace_tags;
  Optional<std::string> trace_source_tag;
  bool use_cached_encoded_tags = false;

  const bool needs_trace_tags_vector =
      std::find(injection_styles_.begin(), injection_styles_.end(),
                PropagationStyle::W3C) != injection_styles_.end();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    make_sampling_decision_if_null();
    assert(sampling_decision_);
    sampling_decision = *sampling_decision_;
    trace_source_tag = find_trace_source_tag(spans_.front()->tags);

    if (!trace_source_tag) {
      if (encoded_trace_tags_) {
        cached_encoded_trace_tags = encoded_trace_tags_;
        use_cached_encoded_tags = true;
      } else if (trace_tags_.empty()) {
        use_cached_encoded_tags = true;
      }
    }
    if (needs_trace_tags_vector || !use_cached_encoded_tags) {
      trace_tags = trace_tags_;
    }
  }

  // When tracing (the product) is disabled, skip tracing context propagation
  // when:
  //  - the local root span is NOT created by another product (no `_dd.p.ts`)
  //  - sampling priority is DROP
  if (!tracing_enabled_) {
    if (!trace_source_tag && sampling_decision.priority <= 0) {
      writer.erase("x-datadog-trace-id");
      writer.erase("x-datadog-parent-id");
      writer.erase("x-datadog-sampling-priority");
      writer.erase("x-datadog-origin");
      writer.erase("x-datadog-trace-id");
      writer.erase("x-datadog-tags");
      writer.erase("x-b3-traceid");
      writer.erase("x-b3-spanid");
      writer.erase("x-b3-sampled");
      writer.erase("x-datadog-origin");
      writer.erase("traceparent");
      writer.erase("tracestate");
      return false;
    }
  }

  // Add `_dd.p.ts` to `trace_tags` for context propagation.
  if (trace_source_tag) {
    trace_tags.emplace_back(tags::internal::trace_source, *trace_source_tag);
  }

  Optional<std::string> freshly_encoded_trace_tags;
  auto encoded_tags_view = [&]() -> StringView {
    if (use_cached_encoded_tags) {
      return cached_encoded_trace_tags ? StringView(*cached_encoded_trace_tags)
                                       : StringView{};
    }
    if (!freshly_encoded_trace_tags) {
      freshly_encoded_trace_tags = encode_tags(trace_tags);
    }
    return *freshly_encoded_trace_tags;
  };

  bool trace_tags_too_large = false;
  for (const auto style : injection_styles_) {
    switch (style) {
      case PropagationStyle::DATADOG:
        set_integer_header(writer, "x-datadog-trace-id", span.trace_id.low);
        set_integer_header(writer, "x-datadog-parent-id", span.span_id);
        set_integer_header(writer, "x-datadog-sampling-priority",
                           sampling_decision.priority);
        if (origin_) {
          writer.set("x-datadog-origin", *origin_);
        }
        if (inject_encoded_trace_tags(writer, encoded_tags_view(),
                                      tags_header_max_size_, *logger_)) {
          trace_tags_too_large = true;
        }

        telemetry::counter::increment(metrics::tracer::trace_context::injected,
                                      {"header_style:datadog"});
        break;
      case PropagationStyle::B3:
        if (span.trace_id.high) {
          writer.set("x-b3-traceid", span.trace_id.hex_padded());
        } else {
          writer.set("x-b3-traceid", hex_padded(span.trace_id.low));
        }
        writer.set("x-b3-spanid", hex_padded(span.span_id));
        writer.set("x-b3-sampled", sampling_decision.priority > 0 ? "1" : "0");
        if (origin_) {
          writer.set("x-datadog-origin", *origin_);
        }
        if (inject_encoded_trace_tags(writer, encoded_tags_view(),
                                      tags_header_max_size_, *logger_)) {
          trace_tags_too_large = true;
        }
        telemetry::counter::increment(metrics::tracer::trace_context::injected,
                                      {"header_style:b3multi"});
        break;
      case PropagationStyle::W3C: {
        const Optional<OtelTraceState> resolved_otel_w3c_tracestate =
            resolve_otel_tracestate(span.trace_id, sampling_decision,
                                    otel_w3c_tracestate_);
        writer.set("traceparent",
                   encode_traceparent(span.trace_id, span.span_id,
                                      sampling_decision.priority));
        writer.set(
            "tracestate",
            encode_tracestate(span.span_id, sampling_decision.priority, origin_,
                              trace_tags, additional_datadog_w3c_tracestate_,
                              resolved_otel_w3c_tracestate,
                              additional_w3c_tracestate_));
        telemetry::counter::increment(metrics::tracer::trace_context::injected,
                                      {"header_style:tracecontext"});
        break;
      }
      default:
        break;
    }
  }

  if (trace_tags_too_large) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::unordered_map<std::string, std::string>& local_root_tags =
        spans_.front()->tags;
    local_root_tags[tags::internal::propagation_error] = "inject_max_size";
  }

  return true;
}

SpanData& TraceSegment::local_root() const { return *spans_.front(); }

}  // namespace datadog::tracing
