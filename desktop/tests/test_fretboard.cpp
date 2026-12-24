#include <catch_amalgamated.hpp>
#include "tabs/SongsterrImporter.h"
#include "tabs/InstrumentPresets.h"
#include "audio/VirtualGuitarEngine.h"
#include <vector>
#include <cmath>

TEST_CASE("Songsterr ExtractSongId parses URL", "[tabs][songsterr]") {
    REQUIRE(SongsterrImporter::ExtractSongId("https://www.songsterr.com/a/wsa/metallica-master-of-puppets-tab-s455118") == 455118);
    REQUIRE(SongsterrImporter::ExtractSongId("https://songsterr.com/?song=12345") == 12345);
    REQUIRE(SongsterrImporter::ExtractSongId("no-id-here") == 0);
}

TEST_CASE("Songsterr ParseSongJson parses tracks fixture", "[tabs][songsterr]") {
    const std::string json = R"JSON(
    {
      "title": "Test Song",
      "tracks": [
        {
          "name": "Lead Guitar",
          "instrument": "electric_guitar",
          "tuning": [40,45,50,55,59,64],
          "measures": [
            { "beats": [
              { "duration": [1,8], "notes": [ {"string":1,"fret":0}, {"string":2,"fret":1} ] },
              { "duration": [1,8], "notes": [ {"string":3,"fret":2} ] }
            ]}
          ]
        },
        {
          "name": "Drums",
          "instrument": "drums",
          "tuning": [],
          "measures": []
        },
        {
          "name": "Bass",
          "instrument": "bass_guitar",
          "tuning": [28,33,38,43],
          "measures": [
            { "beats": [
              { "duration": [1,4], "notes": [ {"string":4,"fret":0} ] }
            ]}
          ]
        }
      ]
    })JSON";

    auto r = SongsterrImporter::ParseSongJson(json, "fixture");
    REQUIRE(r.ok);
    REQUIRE(r.songTitle == "Test Song");
    REQUIRE(r.tracks.size() == 2); // drums filtered out
    REQUIRE(r.tracks[0].title == "Lead Guitar");
    REQUIRE(r.tracks[0].numStrings == 6);
    REQUIRE(r.tracks[0].tuningMidi.size() == 6);
    // tuning was low->high [40..64] -> should be reversed to 1st->last [64..40]
    REQUIRE(r.tracks[0].tuningMidi[0] == 64);
    REQUIRE(r.tracks[0].tuningMidi[5] == 40);
    REQUIRE(r.tracks[0].notes.size() == 3);
    REQUIRE(r.tracks[0].notes[0].fret == 0);
    REQUIRE(r.tracks[0].notes[0].midiPitch == 64); // open 1st string

    REQUIRE(r.tracks[1].title == "Bass");
    REQUIRE(r.tracks[1].numStrings == 4);
    REQUIRE(r.tracks[1].tuningMidi[0] == 43);
}

TEST_CASE("MapMidiToFret handles ukulele re-entrant GCEA", "[tabs][mapping]") {
    auto profiles = BuiltinInstrumentProfiles();
    const InstrumentProfile* uke = nullptr;
    for (auto& p : profiles) if (p.tuningName == "Standard GCEA") uke = &p;
    REQUIRE(uke != nullptr);
    REQUIRE(uke->tuningMidi.size() == 4);
    REQUIRE(uke->tuningMidi[0] == 69); // A4 (1st)
    REQUIRE(uke->tuningMidi[3] == 67); // G4 (4th, re-entrant high)

    // open 4th string is G4 = 67
    auto m = MapMidiToFret(*uke, 67, 12);
    REQUIRE(m.stringIdx == 3);
    REQUIRE(m.fret == 0);

    // C4 = 60 is open 3rd string
    auto m2 = MapMidiToFret(*uke, 60, 12);
    REQUIRE(m2.stringIdx == 2);
    REQUIRE(m2.fret == 0);

    // A4=69 open 1st
    auto m3 = MapMidiToFret(*uke, 69, 12);
    REQUIRE(m3.stringIdx == 0);
    REQUIRE(m3.fret == 0);
}

TEST_CASE("MapPitchHzToFret maps E2 on standard guitar", "[tabs][mapping]") {
    auto profiles = BuiltinInstrumentProfiles();
    const auto& gtr = profiles[0]; // Standard E
    auto m = MapPitchHzToFret(gtr, 82.41f, 440.0f, 24);
    REQUIRE(m.stringIdx == 5); // 6th string (index 5) open E2
    REQUIRE(m.fret == 0);
    REQUIRE(std::fabs(m.cents) < 10.0f);
}

TEST_CASE("VirtualGuitarEngine produces non-zero DI signal", "[tabs][vguitar]") {
    VirtualGuitarEngine vg;
    vg.setEnabled(true);
    vg.setGain(0.8f);
    GuitarCmd c; c.type = GuitarCmd::NoteOn; c.stringIdx = 0; c.fret = 0; c.midiPitch = 64; c.velocity = 0.9f;
    REQUIRE(vg.pushCommand(c));

    std::vector<float> l(512, 0.0f), r(512, 0.0f);
    vg.renderAdd(l.data(), r.data(), 512, 48000.0);

    float maxAbs = 0.0f;
    for (float v : l) maxAbs = std::max(maxAbs, std::fabs(v));
    REQUIRE(maxAbs > 0.001f);
    REQUIRE(vg.activeVoiceCount() > 0);
}
