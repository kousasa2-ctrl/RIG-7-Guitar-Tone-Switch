#include <catch_amalgamated.hpp>

#include "presets/NgrrLoader.h"

#include <filesystem>

TEST_CASE("NgrrLoader scans presets without a limit") {
    const std::string dir = R"(E:\rig\legacy_python\plugins\presets7\Guitar Rig 7\Rack Presets)";
    if (!std::filesystem::exists(dir)) return;
    auto all = NgrrLoader::scan(dir);
    REQUIRE(all.size() > 100);
    for (const auto& p : all) REQUIRE(std::filesystem::path(p).extension() == ".ngrr");
    std::vector<char> blob;
    REQUIRE(NgrrLoader::read(all.front(), blob));
    REQUIRE(blob.size() > 1000);
}
