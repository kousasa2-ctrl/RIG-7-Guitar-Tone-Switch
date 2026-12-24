#include <catch_amalgamated.hpp>
#include "ui/WidgetManager.h"
#include "audio/PitchDetector.h"
#include <cmath>
#include <vector>
#include <numbers>

static std::vector<float> makeSine(float freq, int sr, int n) {
    std::vector<float> out((size_t)n, 0.0f);
    for (int i=0;i<n;++i) out[(size_t)i] = std::sin(2.0f * 3.14159265358979323846f * freq * (float)i / (float)sr);
    return out;
}

TEST_CASE("PitchDetector YIN detects E2/A2/A4/E1", "[widgets][pitch]") {
    const int sr = 48000;
    PitchDetectorYin det(sr, 4096);

    SECTION("A4 440Hz") {
        auto s = makeSine(440.0f, sr, 4096);
        auto r = det.detect(s.data(), s.size(), 28.0f, 1200.0f);
        REQUIRE(r.frequencyHz > 0.0f);
        REQUIRE(std::fabs(r.frequencyHz - 440.0f) < 2.0f);
    }
    SECTION("A2 110Hz") {
        auto s = makeSine(110.0f, sr, 4096);
        auto r = det.detect(s.data(), s.size(), 28.0f, 1200.0f);
        REQUIRE(r.frequencyHz > 0.0f);
        REQUIRE(std::fabs(r.frequencyHz - 110.0f) < 2.0f);
    }
    SECTION("E2 82.41Hz") {
        auto s = makeSine(82.41f, sr, 4096);
        auto r = det.detect(s.data(), s.size(), 28.0f, 1200.0f);
        REQUIRE(r.frequencyHz > 0.0f);
        REQUIRE(std::fabs(r.frequencyHz - 82.41f) < 2.0f);
    }
    SECTION("E1 41.20Hz bass") {
        // need longer buffer for low freq
        PitchDetectorYin det2(sr, 8192);
        auto s = makeSine(41.20f, sr, 8192);
        auto r = det2.detect(s.data(), s.size(), 28.0f, 1200.0f);
        REQUIRE(r.frequencyHz > 0.0f);
        REQUIRE(std::fabs(r.frequencyHz - 41.20f) < 2.5f);
    }
}

TEST_CASE("WidgetManager serialize/deserialize preserves order and settings", "[widgets][layout]") {
    WidgetManager wm;
    wm.registerWidget("audio_visualizer", "Живая анимация звука", true);
    wm.registerWidget("system_monitor", "Монитор системы и аудио", true);
    wm.registerWidget("tuner", "Тюнер", true);
    wm.registerWidget("tapedeck", "Магнитофон (Pre / Post)", true);

    // mutate
    auto* tuner = wm.find("tuner");
    REQUIRE(tuner != nullptr);
    tuner->visible = true;
    tuner->expanded = true;
    tuner->settingsOpen = true;
    tuner->set("a4", "442.0");

    auto* viz = wm.find("audio_visualizer");
    REQUIRE(viz != nullptr);
    viz->visible = false;
    viz->set("mode", "2");
    viz->set("source", "0");

    // reorder: move tapedeck to front by serializing manual order
    // simulate reorder by deserializing a crafted order
    std::string blob = wm.serialize();
    REQUIRE(blob.find("tuner") != std::string::npos);
    REQUIRE(blob.find("audio_visualizer") != std::string::npos);

    WidgetManager wm2;
    wm2.registerWidget("audio_visualizer", "Живая анимация звука", true);
    wm2.registerWidget("system_monitor", "Монитор системы и аудио", true);
    wm2.registerWidget("tuner", "Тюнер", true);
    wm2.registerWidget("tapedeck", "Магнитофон (Pre / Post)", true);
    wm2.deserialize(blob);

    auto* t2 = wm2.find("tuner");
    REQUIRE(t2 != nullptr);
    REQUIRE(t2->visible == true);
    REQUIRE(t2->expanded == true);
    REQUIRE(t2->settingsOpen == true);
    REQUIRE(t2->get("a4") == "442.0");

    auto* v2 = wm2.find("audio_visualizer");
    REQUIRE(v2 != nullptr);
    REQUIRE(v2->visible == false);
    REQUIRE(v2->getInt("mode", -1) == 2);
    REQUIRE(v2->getInt("source", -1) == 0);

    // order preserved: same as wm
    REQUIRE(wm2.entries().size() == wm.entries().size());
    for (size_t i=0;i<wm.entries().size();++i) {
        REQUIRE(wm2.entries()[i].state.id == wm.entries()[i].state.id);
    }
}

TEST_CASE("WidgetManager deserialize handles unknown and missing entries", "[widgets][layout]") {
    WidgetManager wm;
    wm.registerWidget("audio_visualizer", "A", true);
    wm.registerWidget("tuner", "T", true);

    // blob contains only tuner plus unknown
    wm.deserialize("tuner|1|0|0|a4=432.00;unknown|1|0|0|");
    REQUIRE(wm.entries().size() == 2);
    REQUIRE(wm.entries()[0].state.id == "tuner");
    REQUIRE(wm.entries()[0].state.get("a4") == "432.00");
    // audio_visualizer should still exist (appended)
    REQUIRE(wm.find("audio_visualizer") != nullptr);
}
