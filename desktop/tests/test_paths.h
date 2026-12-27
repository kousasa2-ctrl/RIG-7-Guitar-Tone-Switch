#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

namespace rig_test_paths {

inline std::string csvDataDir() {
    return (std::filesystem::path(__FILE__).parent_path() / ".." / "assets" / "presets_db").string();
}

inline std::string presetStatesDir() {
    return (std::filesystem::path(__FILE__).parent_path() / ".." / "assets" / "preset_states").string();
}

inline std::string ngrrPresetsDir() {
    const char* env = std::getenv("RIG_TEST_DATA_DIR");
    if (env && *env) return (std::filesystem::path(env) / "Rack Presets").string();
    return std::string();
}

inline std::string ngrrPresetPath(const std::string& file) {
    const char* env = std::getenv("RIG_TEST_DATA_DIR");
    if (env && *env) return (std::filesystem::path(env) / "Rack Presets" / file).string();
    return std::string();
}

inline std::string vst3PluginPath() {
    const char* env = std::getenv("RIG_TEST_DATA_DIR");
    if (env && *env) return (std::filesystem::path(env) / "Guitar Rig 7.vst3").string();
    return std::string();
}

}  // namespace rig_test_paths
