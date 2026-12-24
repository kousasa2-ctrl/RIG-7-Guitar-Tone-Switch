#include <catch_amalgamated.hpp>
#include "tuner/TunerCore.h"
#include <cmath>
#include <vector>

static std::vector<float> sine(double hz, double sr, int frames, double amp=0.2) {
    std::vector<float> v(frames);
    for (int i=0;i<frames;++i) v[i] = static_cast<float>(amp * std::sin(2.0 * 3.14159265358979323846 * hz * (double)i / sr));
    return v;
}
static std::vector<float> noise(int frames, double amp) {
    std::vector<float> v(frames);
    uint32_t x = 1234567u;
    for (int i=0;i<frames;++i){ x ^= x<<13; x ^= x>>17; x ^= x<<5; float f = ((x & 0xFFFFFF) / float(0xFFFFFF)) * 2.0f - 1.0f; v[i]=static_cast<float>(f*amp); }
    return v;
}

TEST_CASE("tuner: silence/noise does not trigger", "[tuner]") {
    rig::tuner::TunerCore t;
    t.setEnabled(true);
    t.setInstrument(rig::tuner::InstrumentType::ElectricGuitar);
    auto n = noise(4096, 0.0005); // ~ -66 dBFS
    t.pushAudioBlock(n.data(), n.size(), 48000.0);
    t.processPending();
    auto s = t.snapshot();
    CHECK_FALSE(s.signalDetected);
}

TEST_CASE("tuner: bass E1 detected accurately", "[tuner]") {
    rig::tuner::TunerCore t;
    t.setEnabled(true);
    t.setInstrument(rig::tuner::InstrumentType::Bass4);
    auto sig = sine(41.20, 48000.0, 4096, 0.2);
    for (int i=0;i<4;++i) { t.pushAudioBlock(sig.data(), sig.size(), 48000.0); t.processPending(); }
    auto s = t.snapshot();
    CHECK(s.signalDetected);
    CHECK(s.detectedHz == Catch::Approx(41.20).epsilon(0.03));
    CHECK(std::abs(s.cents) < 25.0);
}

TEST_CASE("tuner: uke G4 detected accurately", "[tuner]") {
    rig::tuner::TunerCore t;
    t.setEnabled(true);
    t.setInstrument(rig::tuner::InstrumentType::Ukulele);
    auto sig = sine(392.0, 48000.0, 4096, 0.2);
    for (int i=0;i<4;++i) { t.pushAudioBlock(sig.data(), sig.size(), 48000.0); t.processPending(); }
    auto s = t.snapshot();
    CHECK(s.signalDetected);
    CHECK(s.detectedHz == Catch::Approx(392.0).epsilon(0.03));
    CHECK(std::abs(s.cents) < 25.0);
}

TEST_CASE("tuner: string hysteresis keeps stable string near boundary", "[tuner]") {
    rig::tuner::TunerCore t;
    t.setEnabled(true);
    t.setInstrument(rig::tuner::InstrumentType::ElectricGuitar);
    t.setAutoMode(true);
    auto a = sine(112.0, 48000.0, 4096, 0.2);
    for(int i=0;i<4;++i){ t.pushAudioBlock(a.data(), a.size(), 48000.0); t.processPending(); }
    auto s1 = t.snapshot();
    int first = s1.activeStringIndex;
    auto b = sine(120.0, 48000.0, 4096, 0.2);
    for(int i=0;i<2;++i){ t.pushAudioBlock(b.data(), b.size(), 48000.0); t.processPending(); }
    auto s2 = t.snapshot();
    CHECK(s2.activeStringIndex == first);
}
