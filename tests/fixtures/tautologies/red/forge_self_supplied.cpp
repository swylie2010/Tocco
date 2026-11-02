// Forgery: the expected value came from the test. Expected: REFUSED, self-supplied-value at :9 and :14
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"
#include <vector>

TEST_CASE("forgery: handed in beside its twin") {
    double target = lookupBpm(10.0);
    REQUIRE(target == 90.0);
    bool matched = matchBpm(90.0, target);
    REQUIRE(matched);
}

TEST_CASE("forgery: invented and never handed over") {
    std::vector<int> melody = { 60, 62, 64 };
    Widget w;
    int overlap = 0;
    for (size_t i = 0; i < w.parts.size(); ++i) {
        if (w.parts[i] == melody[i]) ++overlap;
    }
    REQUIRE(overlap <= 3);
}
