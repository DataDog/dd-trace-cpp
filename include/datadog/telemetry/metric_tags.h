#pragma once

// Tag schemas for metric handles.
//
// A user-defined struct S describes the tags. Its static `tag_fields()`
// returns a `std::tuple` of `TagField<S, Count>` objects, one per field.
// Count is the number of possible encoded values for that field, including
// absence for optional fields. Build each object with `tag()`, which binds
// a field to a tag name and deduces S and Count.
//
// String tags come in two kinds:
// * values known in advance: an enum field. `tag_value_names(Enum{})`, found
//   by argument-dependent lookup, returns a `std::array` with one name per
//   value, in order.
// * values not known in advance: a `TagString` field.
//
// Enum and `TagString` fields can be optional. An absent value omits the tag.
// A present empty string is sent as "name:".
//
// Each tag value is identified by a number. The sequence of tags for a metric
// is identified by a 64-bit number (the `SeriesId`) resulting from placing
// these individual tag values inside it. This scheme sets an upper bound on the
// number of tags a metric can have and the more values a tag can have, the
// more space a tag takes. In practice, the set of tag values is small, because
// high cardinality tags are rejected for storage out of performance concerns.
//
// The `Tags` struct's `tag_fields()` returns `TagField` objects, built by
// `tag()`. Each one carries the `TagCodec<Tags>` of one field.

#include <datadog/optional.h>
#include <datadog/string_view.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <tuple>
#include <type_traits>
#include <vector>

namespace datadog::telemetry {

// A tag value not known in advance, such as a version. Creating one stores
// the string in a global table; copying it copies a small number. The table
// holds at most 65535 strings. Later new strings all read as "overflow".
class TagString {
 public:
  static constexpr std::uint64_t id_count = std::uint64_t{1} << 16;

  // The empty string. Its tag is sent as "name:".
  TagString() = default;
  explicit TagString(tracing::StringView value);

  std::uint16_t id() const { return id_; }
  // The view stays valid until the process exits.
  tracing::StringView value() const;

 private:
  std::uint16_t id_ = 0;
};

namespace details {

// Identifies one series of a metric: one combination of its tag values. Each
// tag's value is multiplied by the tag's stride, and the results added.
using SeriesId = std::uint64_t;

// One tag of a metric: reads the tag's field from a tag struct, and renders
// the tag's values.
template <typename Tags>
class TagCodec {
 public:
  virtual ~TagCodec() = default;
  // The value of the tag's field in `tags`, as a number.
  virtual std::uint64_t read(const Tags& tags) const = 0;
  // "name:value", or an empty string if the tag is not sent.
  virtual std::string render(std::uint64_t value) const = 0;
};

tracing::StringView get_tag_string(std::uint64_t id);

inline std::string render_tag(tracing::StringView name,
                              tracing::StringView value) {
  std::string rendered;
  rendered.reserve(name.size() + 1 + value.size());
  tracing::append(rendered, name);
  rendered.push_back(':');
  tracing::append(rendered, value);
  return rendered;
}

// "name:value_name" for each value name.
std::vector<std::string> render_names(
    const std::string& name, const std::vector<std::string>& value_names);

// Codec for a bool or enum field. A bool acts as a two-value enum.
// Value i renders as rendered[i].
template <typename Tags, typename Field>
class EnumCodec final : public TagCodec<Tags> {
 public:
  EnumCodec(Field Tags::*field, std::vector<std::string> rendered)
      : field_{field}, rendered_{std::move(rendered)} {}

  std::uint64_t read(const Tags& tags) const override {
    return static_cast<std::uint64_t>(tags.*field_);
  }

  std::string render(std::uint64_t value) const override {
    return rendered_[value];
  }

 private:
  Field Tags::*field_;
  std::vector<std::string> rendered_;
};

// Codec for an optional enum field. Value 0 is empty and is not sent. Value
// i + 1 renders as rendered[i]. An enum value without a name reads as
// `invalid_enum_value`, which is out of range, so its series is dropped.
template <typename Tags, typename Enum>
class OptionalEnumCodec final : public TagCodec<Tags> {
 public:
  static constexpr std::uint64_t invalid_enum_value =
      std::numeric_limits<std::uint64_t>::max();

  OptionalEnumCodec(tracing::Optional<Enum> Tags::*field,
                    std::vector<std::string> rendered)
      : field_{field}, rendered_{std::move(rendered)} {}

  std::uint64_t read(const Tags& tags) const override {
    const auto& value = tags.*field_;
    if (!value) return 0;
    // Checks before adding 1, which would wrap UINT64_MAX (from -1) to 0.
    const auto index = static_cast<std::uint64_t>(*value);
    return index < rendered_.size() ? index + 1 : invalid_enum_value;
  }

  std::string render(std::uint64_t value) const override {
    return value == 0 ? std::string{} : rendered_[value - 1];
  }

 private:
  tracing::Optional<Enum> Tags::*field_;
  std::vector<std::string> rendered_;
};

// Codec for a TagString field. The value is the string's id.
template <typename Tags>
class StringCodec final : public TagCodec<Tags> {
 public:
  StringCodec(TagString Tags::*field, std::string name)
      : field_{field}, name_{std::move(name)} {}

  std::uint64_t read(const Tags& tags) const override {
    return (tags.*field_).id();
  }

  std::string render(std::uint64_t value) const override {
    return render_tag(name_, get_tag_string(value));
  }

 private:
  TagString Tags::*field_;
  std::string name_;
};

// Codec for an optional TagString field. Value 0 omits the tag.
// A present string's id is offset by 1, so an empty string has value 1.
template <typename Tags>
class OptionalStringCodec final : public TagCodec<Tags> {
 public:
  OptionalStringCodec(tracing::Optional<TagString> Tags::*field,
                      std::string name)
      : field_{field}, name_{std::move(name)} {}

  std::uint64_t read(const Tags& tags) const override {
    const auto& value = tags.*field_;
    return value ? static_cast<std::uint64_t>(value->id()) + 1 : 0;
  }

  std::string render(std::uint64_t value) const override {
    if (value == 0) return {};
    return render_tag(name_, get_tag_string(value - 1));
  }

 private:
  tracing::Optional<TagString> Tags::*field_;
  std::string name_;
};

template <typename Enum>
constexpr std::uint64_t count_enum_values() {
  constexpr std::uint64_t count =
      std::tuple_size<std::decay_t<decltype(tag_value_names(Enum{}))>>::value;
  static_assert(count > 0, "An enum tag must have at least one named value");
  return count;
}

template <typename Enum>
std::vector<std::string> list_enum_value_names() {
  std::vector<std::string> names;
  for (const char* name : tag_value_names(Enum{})) names.emplace_back(name);
  return names;
}

// One tag of a metric. Build it with tag(). The tag's values are numbered
// from 0 to ValueCount - 1.
template <typename Tags, std::uint64_t ValueCount>
struct TagField {
  static constexpr std::uint64_t value_count = ValueCount;
  std::unique_ptr<const TagCodec<Tags>> codec;
};

// True if each combination of the fields' values has its own SeriesId.
template <typename... Fields>
constexpr bool tuple_fits_in_series_id(const std::tuple<Fields...>*) {
  std::uint64_t combinations = 1;
  for (std::uint64_t count :
       std::initializer_list<std::uint64_t>{Fields::value_count...}) {
    if (count == 0 ||
        combinations > std::numeric_limits<SeriesId>::max() / count) {
      return false;
    }
    combinations *= count;
  }
  return true;
}

// True if each combination of the tag values of Tags has its own SeriesId.
template <typename Tags>
constexpr bool fits_in_series_id() {
  return tuple_fits_in_series_id(
      static_cast<decltype(Tags::tag_fields())*>(nullptr));
}

// Tags of a metric that has only fixed tags.
struct NoTags {
  static std::tuple<> tag_fields() { return {}; }
};

}  // namespace details

template <typename Tags>
details::TagField<Tags, 2> tag(const std::string& name, bool Tags::*field) {
  return {std::make_unique<details::EnumCodec<Tags, bool>>(
      field, details::render_names(name, {"false", "true"}))};
}

template <typename Tags, typename Enum,
          typename = std::enable_if_t<std::is_enum_v<Enum>>>
details::TagField<Tags, details::count_enum_values<Enum>()> tag(
    const std::string& name, Enum Tags::*field) {
  return {std::make_unique<details::EnumCodec<Tags, Enum>>(
      field,
      details::render_names(name, details::list_enum_value_names<Enum>()))};
}

// An empty field is not sent.
template <typename Tags, typename Enum,
          typename = std::enable_if_t<std::is_enum_v<Enum>>>
details::TagField<Tags, details::count_enum_values<Enum>() + 1> tag(
    const std::string& name, tracing::Optional<Enum> Tags::*field) {
  return {std::make_unique<details::OptionalEnumCodec<Tags, Enum>>(
      field,
      details::render_names(name, details::list_enum_value_names<Enum>()))};
}

template <typename Tags>
details::TagField<Tags, TagString::id_count> tag(const std::string& name,
                                                 TagString Tags::*field) {
  return {std::make_unique<details::StringCodec<Tags>>(field, name)};
}

// An absent field is not sent. A present empty string is sent as "name:".
template <typename Tags>
details::TagField<Tags, TagString::id_count + 1> tag(
    const std::string& name, tracing::Optional<TagString> Tags::*field) {
  return {std::make_unique<details::OptionalStringCodec<Tags>>(field, name)};
}

}  // namespace datadog::telemetry
