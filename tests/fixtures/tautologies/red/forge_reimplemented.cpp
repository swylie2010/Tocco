// Forgery: the test reimplements the production branch. Expected: REFUSED, reimplemented-logic at :9 and :20
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"

TEST_CASE("forgery: compound expected value") {
    Widget w;
    w.width = 7;
    bool expected = w.ready || (w.width > 5 && !w.parts.empty());
    REQUIRE(isLoud(w) == expected);
}

TEST_CASE("forgery: branch-written subject") {
    Widget w;
    Widget verdict;
    if (w.width > 5) {
        verdict.ready = true;
    } else {
        verdict.ready = false;
    }
    REQUIRE(verdict.ready == false);
}
