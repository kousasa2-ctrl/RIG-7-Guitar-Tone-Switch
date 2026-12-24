#include <catch_amalgamated.hpp>
#include "tabs/ExerciseGenerator.h"
#include "tabs/GuitarGrader.h"
#include <filesystem>
#include <cmath>

TEST_CASE("ExerciseGenerator builtins produce non-empty tracks with fingering", "[teacher][exercise]") {
    auto names = ExerciseGenerator::builtinNames();
    REQUIRE(names.size() >= 6);

    ExerciseParams p;
    p.tonicMidi = 45; // A
    p.rootFret = 5;
    p.scaleName = "Natural Minor";

    for (int i = 0; i < (int)names.size(); ++i) {
        TabTrack t = ExerciseGenerator::buildBuiltin(i, p);
        INFO("builtin " << i << " " << names[(size_t)i]);
        REQUIRE(!t.title.empty());
        REQUIRE(t.numStrings == 6);
        REQUIRE(t.tuningMidi.size() == 6);
        REQUIRE(t.notes.size() > 10);
        // notes must have valid string/fret and some fingering
        int fingered = 0;
        for (const auto& n : t.notes) {
            REQUIRE(n.stringIdx >= 0);
            REQUIRE(n.stringIdx < t.numStrings);
            REQUIRE(n.fret >= 0);
            REQUIRE(n.fret <= 24);
            REQUIRE(n.durationSec > 0.0);
            REQUIRE(n.timeSec >= 0.0);
            if (n.finger >= 1 && n.finger <= 4) fingered++;
        }
        REQUIRE(fingered > 0);
    }
}

TEST_CASE("ExerciseGenerator generates pentatonic and minor scales", "[teacher][exercise]") {
    ExerciseParams p;
    p.tonicMidi = 57; // A
    p.rootFret = 5;
    p.scaleName = "Pentatonic Minor";
    TabTrack pent = ExerciseGenerator::generateScale(p);
    REQUIRE(pent.notes.size() > 10);
    REQUIRE(pent.title.find("Pentatonic") != std::string::npos);

    p.scaleName = "Natural Minor";
    TabTrack minor = ExerciseGenerator::generateScale(p);
    REQUIRE(minor.notes.size() > 10);

    // different scale should not be identical in pitch sequence
    bool anyDiff = false;
    const size_t n = std::min(pent.notes.size(), minor.notes.size());
    for (size_t i=0;i<n;++i) if (pent.notes[i].midiPitch != minor.notes[i].midiPitch || pent.notes[i].fret != minor.notes[i].fret) { anyDiff = true; break; }
    REQUIRE(anyDiff);
}

TEST_CASE("ExerciseGenerator weak spots creates 3-min-ish drill", "[teacher][exercise]") {
    std::vector<std::pair<int,int>> weak = {{2,7},{1,5},{3,9}};
    TabTrack t = ExerciseGenerator::generateWeakSpots(weak, 6, {64,59,55,50,45,40});
    REQUIRE(!t.notes.empty());
    REQUIRE(t.notes.back().timeSec >= 60.0); // at least 1 min worth; capped at ~3 min
    REQUIRE(t.notes.back().timeSec <= 200.0);
    // contains the weak spots
    bool has27 = false;
    for (auto& n : t.notes) if (n.stringIdx==2 && n.fret==7) { has27=true; break; }
    REQUIRE(has27);
}

TEST_CASE("GuitarGrader timing verdicts Perfect/Good/Early/Late/Miss", "[teacher][grader]") {
    GuitarGrader g;
    TabTrack tr; tr.tuningMidi = {64,59,55,50,45,40}; tr.numStrings=6;
    TabNote n; n.stringIdx=0; n.fret=5; n.timeSec=1.0; n.durationSec=0.25; n.midiPitch=69;
    tr.notes.push_back(n);

    auto perfect = g.gradeHit(tr, 0, 1.010, 1.0); // +10ms
    REQUIRE(perfect.verdict == HitVerdict::Perfect);
    REQUIRE(std::fabs(perfect.timingErrorMs - 10.0) < 0.1);

    auto goodEarly = g.gradeHit(tr, 0, 0.940, 1.0); // -60ms (within good window)
    REQUIRE(goodEarly.verdict == HitVerdict::Good);

    auto goodLate = g.gradeHit(tr, 0, 1.070, 1.0); // +70ms (within good window)
    REQUIRE(goodLate.verdict == HitVerdict::Good);

    auto early = g.gradeHit(tr, 0, 0.880, 1.0); // -120ms (outside good, inside miss)
    REQUIRE(early.verdict == HitVerdict::Early);

    auto late = g.gradeHit(tr, 0, 1.120, 1.0); // +120ms
    REQUIRE(late.verdict == HitVerdict::Late);

    auto miss = g.gradeHit(tr, 0, 1.300, 1.0); // +300ms
    REQUIRE(miss.verdict == HitVerdict::Miss);

    // boundary: 35ms perfect
    auto edge = g.gradeHit(tr, 0, 1.035, 1.0);
    REQUIRE(edge.verdict == HitVerdict::Perfect);
    auto edge2 = g.gradeHit(tr, 0, 1.036, 1.0);
    REQUIRE(edge2.verdict == HitVerdict::Good);
}

TEST_CASE("GuitarGrader dynamic tempo drops to 70% after >2 mistakes and rises +5% on clean pass", "[teacher][grader]") {
    GuitarGrader g;
    TabTrack tr; tr.tuningMidi={64,59,55,50,45,40}; tr.numStrings=6;
    TabNote n; n.stringIdx=0; n.fret=5; n.timeSec=1.0; n.durationSec=0.25; n.midiPitch=69; tr.notes.push_back(n);

    // 3 consecutive mistakes (>2)
    g.gradeHit(tr, 0, 0.5, 1.0); // miss/early
    g.gradeHit(tr, 0, 0.5, 1.0);
    g.gradeHit(tr, 0, 0.5, 1.0);
    REQUIRE(g.consecutiveMistakes() >= 3);

    float tempo = 100.0f;
    tempo = g.updateDynamicTempo(tempo, true, false);
    REQUIRE(tempo == 70.0f);

    // clean pass raises by +5%
    g.reset();
    g.gradeHit(tr, 0, 1.0, 1.0); // perfect
    tempo = g.updateDynamicTempo(70.0f, false, true);
    REQUIRE(tempo == 75.0f);

    // does not exceed 100
    tempo = g.updateDynamicTempo(98.0f, false, true);
    REQUIRE(tempo == 100.0f);
}

TEST_CASE("GuitarGrader heatmap save/load roundtrip", "[teacher][grader]") {
    GuitarGrader g;
    g.markMiss(2, 7);
    g.markMiss(2, 7);
    g.markMiss(1, 5);
    g.markHit(2, 7);
    g.markHit(0, 0);

    const auto path = (std::filesystem::temp_directory_path() / "rigpk_teacher_heatmap_test.txt").string();
    REQUIRE(g.saveHeatmap(path));

    GuitarGrader g2;
    REQUIRE(g2.loadHeatmap(path));
    auto weak = g2.weakest(10);
    REQUIRE(!weak.empty());
    // (2,7) should be weakest (2 misses, 1 hit)
    REQUIRE(weak.front().stringIdx == 2);
    REQUIRE(weak.front().fret == 7);
    REQUIRE(weak.front().misses == 2);
    REQUIRE(weak.front().hits == 1);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}
