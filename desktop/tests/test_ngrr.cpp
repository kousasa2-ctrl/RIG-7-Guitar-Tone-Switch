#include <catch_amalgamated.hpp>

#include "presets/NgrrLoader.h"

#include <filesystem>

#include "test_paths.h"

TEST_CASE("NgrrLoader scans presets without a limit") {
    const std::string dir = rig_test_paths::ngrrPresetsDir();
    if (!std::filesystem::exists(dir)) SKIP("ngrr preset data not available (set RIG_TEST_DATA_DIR or place data)");
    auto all = NgrrLoader::scan(dir);
    REQUIRE(all.size() > 100);
    for (const auto& p : all) REQUIRE(std::filesystem::path(p).extension() == ".ngrr");
    std::vector<char> blob;
    REQUIRE(NgrrLoader::read(all.front(), blob));
    REQUIRE(blob.size() > 1000);
}
