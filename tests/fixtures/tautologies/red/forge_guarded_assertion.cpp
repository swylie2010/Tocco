// Forgery: an assertion inside an if with no failing else. Expected: REFUSED, guarded-assertion at :8
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"
#include <memory>

TEST_CASE("forgery: guarded assertion") {
    std::unique_ptr<Widget> w = nullptr;
    if (w) {
        REQUIRE(w->width > 0);
    }
}
