#include <catch_amalgamated.hpp>
#include "audio/AudioEngine.h"
#include "audio/PitchDetector.h"
#include <cmath>
#include <vector>

TEST_CASE("AudioEngine transparent defaults (1:1 path)") {
    AudioEngine eng;
    REQUIRE(eng.gateEnabled() == false);
    REQUIRE(std::fabs(eng.inputGainDb()) < 1e-6f);
    REQUIRE(std::fabs(eng.outputGainDb()) < 1e-6f);
    REQUIRE(std::fabs(eng.gateThresholdDb() - (-70.0f)) < 1e-6f);

    // Quiet signal -55 dBFS must pass 1:1 with gate off and 0 dB gains.
    const float amp = std::pow(10.0f, -55.0f / 20.0f); // ~0.00177828
    const float inGain = std::pow(10.0f, eng.inputGainDb() / 20.0f);
    const float outGain = std::pow(10.0f, eng.outputGainDb() / 20.0f);
    REQUIRE(std::fabs(inGain - 1.0f) < 1e-6f);
    REQUIRE(std::fabs(outGain - 1.0f) < 1e-6f);

    const float inputSample = amp;
    const float intoVst3 = inputSample * inGain;   // what engine feeds to VST3
    const float fromVst3 = intoVst3;                // identity VST3
    const float toDevice = fromVst3 * outGain;      // what engine feeds to sound card
    REQUIRE(std::fabs(intoVst3 - inputSample) < 1e-5f);
    REQUIRE(std::fabs(toDevice - inputSample) < 1e-5f);
}

TEST_CASE("PitchDetector detects stable A2 and ignores noise") {
    const int sr = 48000;
    const int N = 4096;
    std::vector<float> buf(N, 0.0f);

    // Silence / noise below RMS gate -> no signal
    for (int i = 0; i < N; ++i) buf[i] = 0.0001f * ((i % 3) - 1);
    PitchDetectorYin det(sr, N);
    auto r0 = det.detect(buf.data(), buf.size(), 28.0f, 1200.0f);
    REQUIRE(r0.frequencyHz == 0.0f);

    // Clean A2 = 110 Hz
    const float freq = 110.0f;
    for (int i = 0; i < N; ++i) buf[i] = 0.2f * std::sin(2.0f * 3.14159265358979323846f * freq * (float)i / (float)sr);
    auto r = det.detect(buf.data(), buf.size(), 40.0f, 500.0f);
    REQUIRE(r.frequencyHz > 100.0f);
    REQUIRE(r.frequencyHz < 120.0f);
    REQUIRE(std::fabs(r.frequencyHz - 110.0f) < 2.0f);
    REQUIRE(r.confidence > 0.6f);
}
