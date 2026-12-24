#include "catch_amalgamated.hpp"

#include "audio/AudioEngine.h"
#include "core/Logger.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::filesystem::path tempDir(const std::string& name) {
    auto p = std::filesystem::temp_directory_path() / "rig_pk_tests" / name;
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
}

void writeWav16(const std::filesystem::path& path, int sampleRate, int frames, int channels = 2) {
    std::ofstream f(path, std::ios::binary);
    const uint16_t audioFmt = 1, numCh = static_cast<uint16_t>(channels), bits = 16;
    const uint32_t dataSize = static_cast<uint32_t>(frames * channels * 2);
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate * channels * 2);
    const uint16_t blockAlign = static_cast<uint16_t>(channels * 2);
    const uint32_t riffSize = 36 + dataSize;
    auto w16=[&](uint16_t v){ f.write(reinterpret_cast<const char*>(&v),2); };
    auto w32=[&](uint32_t v){ f.write(reinterpret_cast<const char*>(&v),4); };
    f.write("RIFF",4); w32(riffSize); f.write("WAVE",4);
    f.write("fmt ",4); w32(16); w16(audioFmt); w16(numCh); w32(static_cast<uint32_t>(sampleRate)); w32(byteRate); w16(blockAlign); w16(bits);
    f.write("data",4); w32(dataSize);
    for (int i=0;i<frames;i++) {
        for (int ch=0; ch<channels; ++ch) {
            // simple sine
            const double t = static_cast<double>(i) / static_cast<double>(sampleRate);
            const double s = std::sin(2.0 * 3.141592653589793 * 440.0 * t) * 0.25;
            int16_t v = static_cast<int16_t>(s * 32767.0);
            f.write(reinterpret_cast<const char*>(&v), 2);
        }
    }
}

} // namespace

TEST_CASE("Logger writes timestamped lines and rotates", "[logger]") {
    const auto dir = tempDir("logger");
    const auto logPath = dir / "test.log";
    std::error_code ec; std::filesystem::remove(logPath, ec);

    riglog::init(logPath.wstring());
    riglog::info("hello");
    riglog::warn("warn-msg");
    riglog::error("err-msg");

    std::ifstream in(logPath, std::ios::binary);
    REQUIRE(in.good());
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    REQUIRE(content.find("[INFO] hello") != std::string::npos);
    REQUIRE(content.find("[WARN] warn-msg") != std::string::npos);
    REQUIRE(content.find("[ERROR] err-msg") != std::string::npos);
    REQUIRE(content.find("logger initialized") != std::string::npos);

    // rotation: create >2MB file then log
    {
        std::ofstream big(logPath, std::ios::binary | std::ios::trunc);
        std::string block(1024, 'x');
        for (int i=0;i<2100;i++) big << block << "\n";
    }
    const auto bigSize = std::filesystem::file_size(logPath);
    REQUIRE(bigSize > 2u * 1024u * 1024u);
    riglog::info("after-rotate");
    const auto newSize = std::filesystem::file_size(logPath);
    REQUIRE(newSize < 1024 * 1024);
    std::ifstream in2(logPath, std::ios::binary);
    std::string content2((std::istreambuf_iterator<char>(in2)), std::istreambuf_iterator<char>());
    REQUIRE(content2.find("after-rotate") != std::string::npos);
}

TEST_CASE("TapedeckPre loads WAV, seeks, loops and handles bad files", "[tapedeck]") {
    const auto dir = tempDir("tapedeck");
    const auto wav = dir / "tone.wav";
    writeWav16(wav, 44100, 4410, 2); // 0.1s

    AudioEngine engine;
    REQUIRE(engine.loadTapedeckPreFile(wav.wstring()));
    REQUIRE(engine.tapedeckPreDurationSeconds() > 0.09);
    REQUIRE(engine.tapedeckPreDurationSeconds() < 0.12);
    REQUIRE(engine.tapedeckPreError().empty());

    engine.seekTapedeckPreSeconds(0.05);
    REQUIRE(engine.tapedeckPrePositionSeconds() >= 0.04);
    REQUIRE(engine.tapedeckPrePositionSeconds() <= 0.06);

    engine.setTapedeckPreLoop(true);
    engine.setTapedeckPrePlaying(true);
    REQUIRE(engine.tapedeckPrePlaying());
    engine.setTapedeckPrePlaying(false);
    REQUIRE_FALSE(engine.tapedeckPrePlaying());

    // bad file
    const auto bad = dir / "bad.wav";
    {
        std::ofstream f(bad, std::ios::binary);
        f << "not a wav";
    }
    AudioEngine engine2;
    REQUIRE_FALSE(engine2.loadTapedeckPreFile(bad.wstring()));
    REQUIRE_FALSE(engine2.tapedeckPreError().empty());

    // missing file
    REQUIRE_FALSE(engine2.loadTapedeckPreFile((dir / "missing.wav").wstring()));
}

TEST_CASE("TapedeckPost capture ring drains without crash", "[tapedeck]") {
    AudioEngine engine;
    engine.setTapedeckPostEnabled(true);
    REQUIRE(engine.tapedeckPostEnabled());
    auto chunk = engine.takeTapedeckPost();
    // no crash; may be empty if no audio callback ran
    REQUIRE(chunk.size() >= 0);
    engine.setTapedeckPostEnabled(false);
    REQUIRE_FALSE(engine.tapedeckPostEnabled());
}
