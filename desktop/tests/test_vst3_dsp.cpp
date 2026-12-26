#include <catch_amalgamated.hpp>

#include "audio/AudioEngine.h"
#include "vst3/Vst3Host.h"

#include <cmath>
#include <limits>
#include <vector>

TEST_CASE("Vst3Host processBlock produces non-zero RMS") {
    Vst3Host host;
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    std::string path;
    if (envDir && *envDir) {
        path = std::string(envDir) + "/plugins/Guitar Rig 7.vst3";
    } else {
        path = R"(C:\Program Files\Common Files\VST3\Guitar Rig 7.vst3)";
    }
    if (!host.load(path, 48000.0, 256)) {
        SKIP("Guitar Rig 7 VST3 not found — skipping DSP test (no Guitar Rig 7 on this machine)");
    }
    std::vector<float> in(512), l(512), r(512);
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = 0.25f * std::sin(2.0 * 3.141592653589793 * 440.0 * i / 48000.0);
    for (int b = 0; b < 10; ++b) host.processBlock(in.data(), l.data(), r.data(), 512);
    double sum = 0.0;
    for (float v : l) sum += v * v;
    REQUIRE(std::sqrt(sum / l.size()) > 0.0);

    // Device-output safety ceiling used by AudioEngine's VST3 callback.
    REQUIRE(clampOutputSample(0.5f) == 0.5f);
    REQUIRE(clampOutputSample(4.42691f) == 1.0f);
    REQUIRE(clampOutputSample(-2.0f) == -1.0f);
    REQUIRE(clampOutputSample(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    REQUIRE(clampOutputSample(std::numeric_limits<float>::infinity()) == 1.0f);

    AudioEngine engine;
    REQUIRE(!engine.limiterEnabled()); // transparent by default (1:1)
    engine.setLimiterEnabled(true);
    REQUIRE(engine.limiterEnabled());
    engine.setLimiterEnabled(false);
    REQUIRE(!engine.limiterEnabled());

    REQUIRE(host.setSampleRate(44100.0));
    REQUIRE(host.setSampleRate(48000.0));
    REQUIRE(host.parameterCache().size() > 1000);
    std::uint32_t gainId = 0;
    REQUIRE(host.findParamByTitle("Rack Input Gain", gainId));
    REQUIRE(gainId == 257);
    std::size_t stSize = 0;
    std::uint64_t stHash = 0;
    REQUIRE(host.sessionStateInfo(stSize, stHash));
    REQUIRE(stSize > 0);
}
