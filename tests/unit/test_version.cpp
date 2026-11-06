#include <catch2/catch_test_macros.hpp>
#include <common/Version.h>

TEST_CASE("Version matches 0.1.4", "[version]") {
    REQUIRE(MusiqueBox::getVersion() == "0.1.4");
}
