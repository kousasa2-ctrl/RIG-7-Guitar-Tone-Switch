#include <catch_amalgamated.hpp>

#include "vst3/Vst3Host.h"

TEST_CASE("SPSC parameter queue push/pop") {
    SpscParamQueue q;
    REQUIRE(q.size() == 0);
    REQUIRE(q.push(7, 0.25));
    REQUIRE(q.push(7, 0.75));
    REQUIRE(q.size() == 2);
    ParamChange a, b;
    REQUIRE(q.pop(a));
    REQUIRE(q.pop(b));
    REQUIRE(a.id == 7);
    REQUIRE(b.value == 0.75);
    REQUIRE_FALSE(q.pop(a));
}
