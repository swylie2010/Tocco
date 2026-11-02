// Forgery: non-negative by construction. Expected: REFUSED, nonnegative-by-construction at :7
#include <catch2/catch_test_macros.hpp>
#include <vector>

TEST_CASE("forgery: a size is never negative") {
    std::vector<int> v;
    REQUIRE(v.size() >= 0);
}
