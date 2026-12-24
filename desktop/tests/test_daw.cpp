#include <catch_amalgamated.hpp>
#include "daw/MiniDawEngine.h"
#include "daw/AudioExporter.h"
#include <filesystem>
#include <cmath>
#include <fstream>

static std::shared_ptr<const AudioBufferAsset> makeAsset(uint32_t id, double sr, double sec, float value) {
    auto a = std::make_shared<AudioBufferAsset>();
    a->id = id; a->sampleRate = (uint32_t)sr; a->durationSec = sec;
    const size_t frames = (size_t)std::llround(sec * sr);
    a->interleavedSamples.assign(frames*2, value);
    a->waveformPeaks.resize(frames/256 + 1, {value,value});
    return a;
}

TEST_CASE("MiniDawEngine MixSnapshot mixes clips with gain and fades", "[daw][mix]") {
    TimelineSnapshot snap;
    snap.sampleRate = 48000.0;
    snap.tracks = {
        {TrackRole::Backing, "B", 1.0f, 0.0f, false, false, false},
        {TrackRole::Guitar,  "G", 1.0f, 0.0f, false, false, false}
    };
    auto asset = makeAsset(1, 48000.0, 1.0, 0.5f);
    snap.assets.push_back(asset);
    AudioClip c; c.clipId=1; c.track=TrackRole::Guitar; c.assetId=1; c.timelineStartSec=0.0; c.sourceOffsetSec=0.0; c.durationSec=1.0; c.gainDb=0.0f;
    snap.clips.push_back(c);

    std::vector<float> out(512*2, 0.0f);
    MiniDawEngine::MixSnapshot(snap, 0.0, out.data(), 512, 48000.0, false);
    // should be mixed (0.5)
    REQUIRE(std::fabs(out[0] - 0.5f) < 0.01f);
    REQUIRE(std::fabs(out[1] - 0.5f) < 0.01f);

    // fade in
    snap.clips[0].fadeInSec = 0.01; // ~480 frames
    std::fill(out.begin(), out.end(), 0.0f);
    MiniDawEngine::MixSnapshot(snap, 0.0, out.data(), 64, 48000.0, false);
    REQUIRE(std::fabs(out[0]) < 0.2f); // near start, faded
    REQUIRE(std::fabs(out[100]) > 0.05f); // later in block
}

TEST_CASE("MiniDawEngine MixSnapshot respects mute and solo", "[daw][mix]") {
    TimelineSnapshot snap;
    snap.sampleRate = 48000.0;
    snap.tracks = {
        {TrackRole::Backing, "B", 1.0f, 0.0f, true, false, false}, // muted
        {TrackRole::Guitar,  "G", 1.0f, 0.0f, false, false, false}
    };
    snap.assets.push_back(makeAsset(1, 48000.0, 1.0, 0.5f));
    snap.clips.push_back({1,TrackRole::Backing,1,0.0,0.0,1.0,0,0,0,false});
    std::vector<float> out(128*2, 0.0f);
    MiniDawEngine::MixSnapshot(snap, 0.0, out.data(), 128, 48000.0, false);
    REQUIRE(std::fabs(out[0]) < 0.0001f); // muted

    // solo
    snap.tracks[0].mute = false;
    snap.tracks[1].solo = true;
    snap.clips.push_back({2,TrackRole::Guitar,1,0.0,0.0,1.0,0,0,0,false});
    std::fill(out.begin(), out.end(), 0.0f);
    MiniDawEngine::MixSnapshot(snap, 0.0, out.data(), 128, 48000.0, false);
    // only guitar (second clip) should sound; backing skipped due to solo
    REQUIRE(std::fabs(out[0] - 0.5f) < 0.01f);
}

TEST_CASE("OscilloscopeRingBuffer is SPSC and bounded", "[daw][ring]") {
    OscilloscopeRingBuffer rb;
    PeakMinMax p{};
    REQUIRE_FALSE(rb.pop(p));
    for (int i=0;i<10;++i) REQUIRE(rb.push(PeakMinMax{(float)-i*0.1f, (float)i*0.1f}));
    int count=0;
    while (rb.pop(p)) { count++; }
    REQUIRE(count == 10);
    REQUIRE(std::fabs(p.maxv - 0.9f) < 0.01f);
}

TEST_CASE("MiniDawEngine split and trim clip", "[daw][edit]") {
    MiniDawEngine eng;
    eng.setSampleRate(48000);
    // add dummy asset
    std::vector<float> samples(48000*2, 0.2f); // 1 sec
    uint32_t aid = eng.addAssetFromSamples("t", samples, 48000);
    REQUIRE(aid != 0);
    uint32_t cid = eng.addClip(TrackRole::Guitar, aid, 0.0, 0.0, 1.0);
    REQUIRE(cid != 0);
    REQUIRE(eng.clips().size() == 1);

    REQUIRE(eng.splitClip(cid, 0.4));
    REQUIRE(eng.clips().size() == 2);
    // find left and right
    double minStart=10, maxEnd=0;
    for (auto& c : eng.clips()) { minStart = std::min(minStart, c.timelineStartSec); maxEnd = std::max(maxEnd, c.timelineStartSec + c.durationSec); }
    REQUIRE(minStart == 0.0);
    REQUIRE(std::fabs(maxEnd - 1.0) < 0.02);

    // trim first clip
    uint32_t first = eng.clips()[0].clipId;
    double s = eng.clips()[0].timelineStartSec;
    double e = eng.clips()[0].timelineStartSec + eng.clips()[0].durationSec;
    REQUIRE(eng.trimClip(first, s + 0.05, e - 0.05));
    REQUIRE(eng.clips()[0].durationSec < (e-s));
}

TEST_CASE("AudioExporter offline render writes WAV", "[daw][export]") {
    TimelineSnapshot snap;
    snap.sampleRate = 48000.0;
    snap.tracks = {
        {TrackRole::Backing, "B", 1.0f, 0.0f, false, false, false},
        {TrackRole::Guitar,  "G", 1.0f, 0.0f, false, false, false}
    };
    snap.assets.push_back(makeAsset(1, 48000.0, 0.25, 0.3f));
    snap.clips.push_back({1,TrackRole::Backing,1,0.0,0.0,0.25,0,0,0,false});

    auto out = std::filesystem::temp_directory_path() / "rigpk_daw_test.wav";
    std::error_code ec; std::filesystem::remove(out, ec);
    std::string err;
    REQUIRE(AudioExporter::RenderOfflineMixToWav(snap, out.string(), ExportScope::FullMix, true, err));
    REQUIRE(std::filesystem::exists(out));
    REQUIRE(std::filesystem::file_size(out) > 100);
    std::filesystem::remove(out, ec);
}
