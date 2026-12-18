#include <map>

#include "datadog/telemetry/log_binned_distribution.h"
#include "datadog/telemetry/metric_registry.h"
#include "test.h"

using namespace datadog::telemetry;
using datadog::tracing::Optional;
using details::CounterHandle;
using details::DistributionHandle;
using details::MetricRegistry;
using details::RateHandle;

#define METRIC_HANDLE_TEST(x) TEST_CASE(x, "[telemetry][metric_handle]")

namespace {

using Counts = std::map<std::vector<std::string>, std::uint64_t>;

enum class Step { REQUEST_FIRST, REQUEST_BODY };

std::array<const char*, 2> tag_value_names(Step) {
  return {"req.first", "req.body"};
}

struct RequestTags {
  TagString rules_version;
  bool blocked = false;
  Optional<Step> step;

  static auto tag_fields() {
    using Self = RequestTags;
    return std::tuple{tag("rules_version", &Self::rules_version),
                      tag("blocked", &Self::blocked), tag("step", &Self::step)};
  }
};

struct OptionalStringTags {
  Optional<TagString> rules_version;
  bool blocked = false;

  static auto tag_fields() {
    return std::tuple{
        tag("event_rules_version", &OptionalStringTags::rules_version),
        tag("blocked", &OptionalStringTags::blocked)};
  }
};

// Only the first two values have names.
enum class Size { SMALL, LARGE, UNNAMED };

std::array<const char*, 2> tag_value_names(Size) { return {"small", "large"}; }

struct SizeTags {
  Size size = Size::SMALL;

  static auto tag_fields() { return std::tuple{tag("size", &SizeTags::size)}; }
};

// A signed enum can hold -1, which has no name.
enum class Level : int { LOW, HIGH };

std::array<const char*, 2> tag_value_names(Level) { return {"low", "high"}; }

struct LevelTags {
  Optional<Level> level;

  static auto tag_fields() {
    return std::tuple{tag("level", &LevelTags::level)};
  }
};

struct TooManyTags {
  TagString first, second, third, fourth, fifth;

  static auto tag_fields() {
    using Self = TooManyTags;
    return std::tuple{tag("first", &Self::first), tag("second", &Self::second),
                      tag("third", &Self::third), tag("fourth", &Self::fourth),
                      tag("fifth", &Self::fifth)};
  }
};

// A handle for TooManyTags would not compile: 65536^5 combinations do not fit
// in a 64-bit series id.
static_assert(!details::fits_in_series_id<TooManyTags>());
static_assert(details::fits_in_series_id<RequestTags>());

template <typename Metric>
std::map<std::vector<std::string>, typename Metric::Value> by_tags(
    const std::vector<details::MetricSeries<Metric>>& series) {
  std::map<std::vector<std::string>, typename Metric::Value> result;
  for (const auto& one_series : series) {
    result[one_series.tags] = one_series.value;
  }
  return result;
}

std::string sketch_of(std::initializer_list<double> values) {
  LogBinnedDistribution sketch;
  for (double value : values) sketch.record(value);
  return sketch.encode_protobuf();
}

}  // namespace

METRIC_HANDLE_TEST("tag string views survive table growth") {
  using datadog::tracing::StringView;
  static_assert(std::is_same_v<decltype(TagString{}.value()), StringView>);

  const TagString short_string{"stable-view"};
  const std::string long_value(128, 'x');
  const TagString long_string{long_value};
  const StringView short_view = short_string.value();
  const StringView long_view = long_string.value();

  for (std::size_t index = 0; index < 4096; ++index) {
    const std::string value = "tag-string-growth-" + std::to_string(index);
    const TagString added{value};
    REQUIRE(added.value() == value);
  }

  CHECK(short_view == "stable-view");
  CHECK(long_view == long_value);
  CHECK(short_string.value().data() == short_view.data());
  CHECK(long_string.value().data() == long_view.data());
  CHECK(TagString{"stable-view"}.id() == short_string.id());
  CHECK(TagString{long_value}.id() == long_string.id());
  CHECK(TagString{}.value().empty());
  CHECK(details::get_tag_string(TagString::id_count - 1) == "overflow");
}

METRIC_HANDLE_TEST("a counter without tags has one series") {
  MetricRegistry registry;
  const auto requests = std::make_shared<CounterHandle<>>(
      Counter{"requests", "tracers", true},
      std::vector<std::string>{"integration_name:datadog"});
  registry.add<Counter>(requests);
  requests->record({}, 1);
  requests->record({}, 1);

  const auto series = registry.take<Counter>();
  REQUIRE(series.size() == 1);
  CHECK(series[0].metric.name == "requests");
  CHECK(series[0].tags == std::vector<std::string>{"integration_name:datadog"});
  CHECK(series[0].value == 2);
  CHECK(registry.take<Counter>().empty());
}

METRIC_HANDLE_TEST("each combination of tag values is a series") {
  MetricRegistry registry;
  const auto requests = std::make_shared<CounterHandle<RequestTags>>(
      Counter{"waf.requests", "appsec", true},
      std::vector<std::string>{"waf_version:1.30.1"});
  registry.add<Counter>(requests);
  RequestTags tags;
  tags.rules_version = TagString{"1.18.2"};
  requests->record(tags, 1);
  tags.blocked = true;
  tags.step = Step::REQUEST_BODY;
  requests->record(tags, 1);
  tags.rules_version = TagString{"1.18.2"};  // the same string, interned again
  requests->record(tags, 1);

  CHECK(
      by_tags(registry.take<Counter>()) ==
      Counts{
          {{"waf_version:1.30.1", "rules_version:1.18.2", "blocked:false"}, 1},
          {{"waf_version:1.30.1", "rules_version:1.18.2", "blocked:true",
            "step:req.body"},
           2},
      });
}

METRIC_HANDLE_TEST(
    "optional strings distinguish absent, empty, and nonempty tags") {
  MetricRegistry registry;
  const auto requests = std::make_shared<CounterHandle<OptionalStringTags>>(
      Counter{"waf.requests", "appsec", true});
  registry.add<Counter>(requests);
  requests->record({}, 1);
  requests->record({TagString{}, false}, 2);
  requests->record({TagString{"1.18.2"}, false}, 3);
  requests->record({TagString{"1.18.2"}, true}, 4);
  requests->record({TagString{"1.18.2"}, false}, 5);

  CHECK(by_tags(registry.take<Counter>()) ==
        Counts{
            {{"blocked:false"}, 1},
            {{"event_rules_version:", "blocked:false"}, 2},
            {{"event_rules_version:1.18.2", "blocked:false"}, 8},
            {{"event_rules_version:1.18.2", "blocked:true"}, 4},
        });
}

METRIC_HANDLE_TEST("a registry collects counters with different tag structs") {
  MetricRegistry registry;
  const auto sizes = std::make_shared<CounterHandle<SizeTags>>(
      Counter{"sizes", "appsec", true});
  const auto levels = std::make_shared<CounterHandle<LevelTags>>(
      Counter{"levels", "appsec", true});
  registry.add<Counter>(sizes);
  registry.add<Counter>(levels);
  sizes->record({Size::SMALL}, 2);
  levels->record({Level::HIGH}, 3);

  CHECK(by_tags(registry.take<Counter>()) ==
        Counts{{{"size:small"}, 2}, {{"level:high"}, 3}});
}

METRIC_HANDLE_TEST("a dropped handle is forgotten") {
  MetricRegistry registry;
  auto requests =
      std::make_shared<CounterHandle<>>(Counter{"requests", "tracers", true},
                                        std::vector<std::string>{"version:1"});
  registry.add<Counter>(requests);
  requests->record({}, 1);
  requests =
      std::make_shared<CounterHandle<>>(Counter{"requests", "tracers", true},
                                        std::vector<std::string>{"version:2"});
  registry.add<Counter>(requests);
  requests->record({}, 1);

  CHECK(by_tags(registry.take<Counter>()) == Counts{{{"version:2"}, 1}});
}

METRIC_HANDLE_TEST("a rate keeps its last value") {
  MetricRegistry registry;
  const auto rate =
      std::make_shared<RateHandle<>>(Rate{"spans", "tracers", true});
  registry.add<Rate>(rate);
  rate->record({}, 5);
  rate->record({}, 3);
  CHECK(registry.take<Rate>().at(0).value == 3);
}

METRIC_HANDLE_TEST("a distribution has one sketch per series") {
  MetricRegistry registry;
  const auto duration = std::make_shared<DistributionHandle<RequestTags>>(
      Distribution{"waf.duration", "appsec", true});
  registry.add<Distribution>(duration);
  RequestTags tags;
  duration->record(tags, 100);
  duration->record(tags, 250);
  tags.blocked = true;
  duration->record(tags, 7);

  using Sketches = std::map<std::vector<std::string>, EncodedDDSketch>;
  CHECK(by_tags(registry.take<Distribution>()) ==
        Sketches{
            {{"rules_version:", "blocked:false"}, sketch_of({100, 250})},
            {{"rules_version:", "blocked:true"}, sketch_of({7})},
        });
}

METRIC_HANDLE_TEST("an enum value without a name is dropped") {
  MetricRegistry registry;
  const auto bodies = std::make_shared<CounterHandle<SizeTags>>(
      Counter{"bodies", "appsec", true});
  registry.add<Counter>(bodies);
  bodies->record({Size::LARGE}, 1);
  bodies->record({Size::UNNAMED}, 1);

  CHECK(by_tags(registry.take<Counter>()) == Counts{{{"size:large"}, 1}});
}

METRIC_HANDLE_TEST("an optional enum value without a name is dropped") {
  MetricRegistry registry;
  const auto hits = std::make_shared<CounterHandle<LevelTags>>(
      Counter{"hits", "appsec", true});
  registry.add<Counter>(hits);
  hits->record({}, 1);
  hits->record({Level::HIGH}, 1);
  hits->record({static_cast<Level>(-1)}, 1);
  hits->record({static_cast<Level>(2)}, 1);

  CHECK(by_tags(registry.take<Counter>()) ==
        Counts{{{}, 1}, {{"level:high"}, 1}});
}
