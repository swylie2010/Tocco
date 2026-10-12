/** F59 stage 3: the drag autoscroll rule. Timeline visible from x=280 to x=1200,
 * edge zone 30 px, top speed 24 px per tick (values from ui/DragAutoscroll.h's
 * stated constants). Hand-computed: 15 px into the right zone is half speed.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <ui/DragAutoscroll.h>

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F59 s3: autoscroll only near an edge, faster the deeper", "[f59s3][autoscroll]") {
    CHECK(autoscrollStepPixels(700.0f, 280.0f, 1200.0f) == 0.0f);          // middle: never scrolls
    CHECK(autoscrollStepPixels(1170.0f, 280.0f, 1200.0f) == 0.0f);         // exactly at the zone's start
    CHECK(autoscrollStepPixels(1185.0f, 280.0f, 1200.0f) == Approx(12.0f)); // halfway in: half speed
    CHECK(autoscrollStepPixels(1300.0f, 280.0f, 1200.0f) == Approx(24.0f)); // past the edge: capped
    CHECK(autoscrollStepPixels(295.0f, 280.0f, 1200.0f) == Approx(-12.0f)); // left edge scrolls back
    CHECK(autoscrollStepPixels(300.0f, 280.0f, 340.0f) == 0.0f);           // too narrow to tell intent
}
