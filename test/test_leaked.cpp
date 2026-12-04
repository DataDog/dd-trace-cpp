#include "common/leaked.h"
#include "test.h"

using datadog::common::Leaked;

namespace {

struct DestructionProbe {
  int& number;
  bool& destroyed;

  DestructionProbe(int& number, bool& destroyed, std::unique_ptr<int> initial)
      : number{number}, destroyed{destroyed} {
    number = *initial;
  }

  ~DestructionProbe() { destroyed = true; }
};

struct alignas(64) AlignedProbe {
  unsigned char bytes[64];
};

static_assert(sizeof(Leaked<DestructionProbe>) == sizeof(DestructionProbe));
static_assert(alignof(Leaked<DestructionProbe>) == alignof(DestructionProbe));
static_assert(sizeof(Leaked<AlignedProbe>) == sizeof(AlignedProbe));
static_assert(alignof(Leaked<AlignedProbe>) == alignof(AlignedProbe));
static_assert(std::is_trivially_destructible_v<Leaked<DestructionProbe>>);
static_assert(!std::is_copy_constructible_v<Leaked<DestructionProbe>>);
static_assert(!std::is_move_constructible_v<Leaked<DestructionProbe>>);

}  // namespace

TEST_CASE("Leaked forwards arguments and skips destruction", "[leaked]") {
  int number = 0;
  bool destroyed = false;
  {
    Leaked<DestructionProbe> probe{number, destroyed, std::make_unique<int>(7)};
    CHECK(probe->number == 7);
    const Leaked<DestructionProbe>& view = probe;
    CHECK(view->number == 7);
    (*probe).number = 9;
    CHECK(number == 9);
  }
  CHECK_FALSE(destroyed);
}
