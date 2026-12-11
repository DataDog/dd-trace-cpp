#include <datadog/tag_propagation.h>

#include <string>
#include <utility>
#include <vector>

#include "test.h"

using namespace datadog::tracing;

TEST_CASE("decode_tags") {
  SECTION("empty input") {
    const auto decoded = decode_tags("");
    REQUIRE(decoded);
    CHECK(decoded->empty());
    CHECK(decoded->capacity() == 0);
  }

  SECTION("single and multiple tags") {
    const auto decoded =
        decode_tags("_dd.p.dm=-1,_dd.p.tid=6687f24c00000000,_dd.p.eq=a=b");
    REQUIRE(decoded);
    const std::vector<std::pair<std::string, std::string>> expected{
        {"_dd.p.dm", "-1"},
        {"_dd.p.tid", "6687f24c00000000"},
        {"_dd.p.eq", "a=b"},
    };
    CHECK(*decoded == expected);
    CHECK(encode_tags(*decoded) ==
          "_dd.p.dm=-1,_dd.p.tid=6687f24c00000000,_dd.p.eq=a=b");
  }

  SECTION("trailing comma is tolerated") {
    const auto decoded = decode_tags("_dd.p.dm=-1,");
    REQUIRE(decoded);
    const std::vector<std::pair<std::string, std::string>> expected{
        {"_dd.p.dm", "-1"},
    };
    CHECK(*decoded == expected);
  }

  SECTION("missing equals returns error") {
    const auto decoded = decode_tags("_dd.p.dm=-1,broken");
    REQUIRE(!decoded);
    CHECK(decoded.error().code == Error::MALFORMED_TRACE_TAGS);
  }

  SECTION("does not reserve proportional to byte length") {
    const std::string header =
        "_dd.p.dm=-1,_dd.p.long=" + std::string(400, 'a');
    const auto decoded = decode_tags(header);
    REQUIRE(decoded);
    REQUIRE(decoded->size() == 2);
    CHECK(decoded->capacity() < 16);
  }

  SECTION("handles more tags than initial reserve cap") {
    std::string header;
    for (int i = 0; i < 30; ++i) {
      if (i > 0) header += ',';
      header += "_dd.p.k" + std::to_string(i) + "=v" + std::to_string(i);
    }
    const auto decoded = decode_tags(header);
    REQUIRE(decoded);
    REQUIRE(decoded->size() == 30);
    CHECK(encode_tags(*decoded) == header);
  }
}
