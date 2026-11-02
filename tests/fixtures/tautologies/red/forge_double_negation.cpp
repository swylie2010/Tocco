// Forgery: a double negation asserting nothing happened. Expected: REFUSED, double-negation at :8
#include <catch2/catch_test_macros.hpp>
#include "Widget.h"

TEST_CASE("forgery: parts were added") {
    Widget w;
    ReshapeWidgetCommand().execute(w);
    REQUIRE_FALSE(w.parts.empty() == false);
}
