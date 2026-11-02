// Forgery: REQUIRE on a field the exercised path never writes. Expected: REFUSED, struct-default at :9
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"

TEST_CASE("forgery: struct default") {
    Widget w;
    ResizeWidgetCommand cmd;
    cmd.execute(w);
    REQUIRE(w.shape == "round");
}
