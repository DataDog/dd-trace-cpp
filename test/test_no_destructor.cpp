#include "common/no_destructor.h"
#include "test.h"

using datadog::common::NoDestructor;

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

static_assert(sizeof(NoDestructor<DestructionProbe>) ==
              sizeof(DestructionProbe));
static_assert(alignof(NoDestructor<DestructionProbe>) ==
              alignof(DestructionProbe));
static_assert(sizeof(NoDestructor<AlignedProbe>) == sizeof(AlignedProbe));
static_assert(alignof(NoDestructor<AlignedProbe>) == alignof(AlignedProbe));
static_assert(std::is_trivially_destructible_v<NoDestructor<DestructionProbe>>);
static_assert(!std::is_copy_constructible_v<NoDestructor<DestructionProbe>>);
static_assert(!std::is_move_constructible_v<NoDestructor<DestructionProbe>>);

}  // namespace

TEST_CASE("NoDestructor forwards arguments and skips destruction",
          "[no_destructor]") {
  int number = 0;
  bool destroyed = false;
  {
    NoDestructor<DestructionProbe> probe{number, destroyed,
                                         std::make_unique<int>(7)};
    CHECK(probe->number == 7);
    const NoDestructor<DestructionProbe>& view = probe;
    CHECK(view->number == 7);
    (*probe).number = 9;
    CHECK(number == 9);
  }
  CHECK_FALSE(destroyed);
}
