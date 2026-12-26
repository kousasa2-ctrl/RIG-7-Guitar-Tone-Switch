#include <catch_amalgamated.hpp>

#include "presets/NgrrLoader.h"

#include <filesystem>

TEST_CASE("NgrrLoader scans presets without a limit") {
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    if (!envDir || !*envDir) {
        SKIP("RIG_TEST_DATA_DIR not set — skipping preset scan test (no Guitar Rig 7 on this machine)");
    }
    const std::string dir = std::string(envDir) + "/plugins/presets7/Guitar Rig 7/Rack Presets";
    if (!std::filesystem::exists(dir)) {
        SKIP("RIG_TEST_DATA_DIR preset dir not found — skipping");
    }
    auto all = NgrrLoader::scan(dir);
    REQUIRE(all.size() > 100);
    for (const auto& p : all) REQUIRE(std::filesystem::path(p).extension() == ".ngrr");
    std::vector<char> blob;
    REQUIRE(NgrrLoader::read(all.front(), blob));
    REQUIRE(blob.size() > 1000);
}
