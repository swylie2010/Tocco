#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

namespace {
struct CheckResult {
    int exitCode{-1};
    std::string output;
};

CheckResult runCatalogueCheck(const std::string& catalogue, const std::string& geometry)
{
    const std::string root = "tests/fixtures/control_harness_catalogue/";
    const std::string command = "python tools/check_control_harness_catalogue.py --spec-root "
        + root + "specs --catalogue " + root + catalogue + " --geometry-source " + root + geometry
        + " --header " + root + "catalogue.generated.h 2>&1";
    CheckResult result;
    std::array<char, 512> buffer{};
#if defined(_WIN32)
    FILE* pipe = _popen(command.c_str(), "r");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    if (!pipe) return result;
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe))
        result.output += buffer.data();
#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}
}

TEST_CASE("F44 s3 generated catalogue accepts its matching case", "[f44][catalogue]")
{
    const auto result = runCatalogueCheck("green.json", "geometry.cpp");
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.output.find("ACCEPTED 1 cases") != std::string::npos);
}

TEST_CASE("F44 s3 generated catalogue refuses shrinkage and missing geometry", "[f44][catalogue]")
{
    SECTION("a deleted generated case names the missing manifest entry") {
        const auto result = runCatalogueCheck("missing_case.json", "geometry.cpp");
        REQUIRE(result.exitCode != 0);
        REQUIRE(result.output.find("Fixture play") != std::string::npos);
    }
    SECTION("a promised geometry key must actually be published") {
        const auto result = runCatalogueCheck("green.json", "missing_geometry.cpp");
        REQUIRE(result.exitCode != 0);
        REQUIRE(result.output.find("geometry key 'play_btn' is not published") != std::string::npos);
    }
}

TEST_CASE("F44 s3 honest limits cannot be erased", "[f44][catalogue]")
{
    const auto result = runCatalogueCheck("missing_limits.json", "geometry.cpp");
    REQUIRE(result.exitCode != 0);
    REQUIRE(result.output.find("must state its honest limit") != std::string::npos);
}
