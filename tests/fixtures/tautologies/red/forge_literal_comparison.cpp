// Forgery: a comparison with no variable in it. Expected: REFUSED, literal-comparison at :6
#include <catch2/catch_test_macros.hpp>
#include <algorithm>

TEST_CASE("forgery: literal comparison") {
    REQUIRE(std::min(4.0f, 1.0f) <= 1.0f);
}
