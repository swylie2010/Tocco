// Green fixture: assertions that can fail. Expected: ACCEPTED, 0 findings
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"
#include <memory>
#include <vector>

TEST_CASE("real: a command changes the field it owns") {
    Widget w;
    ResizeWidgetCommand cmd;
    cmd.execute(w);
    REQUIRE(w.width == 10);
    REQUIRE(isLoud(w));
}

TEST_CASE("real: a guard that fails when the condition is false") {
    std::unique_ptr<Widget> w = std::make_unique<Widget>();
    if (!w) {
        FAIL("no widget was made");
    }
    REQUIRE(w->width == 0);
}

TEST_CASE("real: an expected value compared inside the assertion") {
    std::vector<int> expected = { 1, 2, 3 };
    Widget w;
    w.parts = { 1, 2, 3 };
    REQUIRE(w.parts == expected);
}
