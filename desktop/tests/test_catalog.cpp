#include <catch_amalgamated.hpp>

#include "presets/PresetCatalog.h"
#include "presets/NgrrLoader.h"

#include <filesystem>
#include <fstream>
#include <cstdlib>

namespace {
std::string testDataDir() {
    const char* env = std::getenv("RIG_TEST_DATA_DIR");
    return env ? std::string(env) : std::string();
}
bool skipIfNoTestData() {
    return testDataDir().empty();
}
std::string assetsDb() {
    auto d = testDataDir();
    return d.empty() ? std::string() : (d + "/assets/presets_db");
}
std::string presetsDir() {
    auto d = testDataDir();
    return d.empty() ? std::string() : (d + "/plugins/presets7/Guitar Rig 7/Rack Presets");
}
}  // namespace

TEST_CASE("CSV parser handles semicolons and quotes") {
    if (skipIfNoTestData()) SKIP("RIG_TEST_DATA_DIR not set — skipping CSV parser test");
    auto rows = PresetCsv::parse(assetsDb() + "/genres.csv");
    REQUIRE(rows.size() > 2);
    REQUIRE(rows.front().front() == "Alternative");
    bool metal = false;
    for (const auto& h : rows.front()) if (h == "Metal") metal = true;
    REQUIRE(metal);
}

TEST_CASE("PresetCatalog filters by multiple tags and matches ngrr files") {
    if (skipIfNoTestData()) SKIP("RIG_TEST_DATA_DIR not set — skipping PresetCatalog filter test");
    const std::string presetsDirPath = presetsDir();
    if (!std::filesystem::exists(presetsDirPath)) SKIP("Preset dir not found — skipping");
    PresetCatalog catalog;
    REQUIRE(catalog.load(assetsDb(), NgrrLoader::scan(presetsDirPath)));
    REQUIRE(catalog.entries().size() > 1000);

    PresetFilters f;
    f.genre = "Metal";
    f.amp = "Van 51";
    auto found = catalog.filter(f, PresetSort::AlphabeticalAsc);
    for (const auto* e : found) {
        REQUIRE(std::filesystem::path(e->path).extension() == ".ngrr");
        bool hasMetal = false, hasVan = false;
        for (const auto& t : e->genres) if (t == "Metal") hasMetal = true;
        for (const auto& t : e->amps) if (t == "Van 51") hasVan = true;
        REQUIRE(hasMetal);
        REQUIRE(hasVan);
    }

    PresetFilters empty;
    auto all = catalog.filter(empty, PresetSort::AlphabeticalDesc);
    REQUIRE(all.size() == catalog.entries().size());
    if (all.size() > 1) REQUIRE(all.front()->name >= all.back()->name);
}

TEST_CASE("PresetCatalog matches real CSV names to ngrr stems (including subfolders) for key categories") {
    if (skipIfNoTestData()) SKIP("RIG_TEST_DATA_DIR not set — skipping category matching test");
    const std::string presetsDirPath = presetsDir();
    if (!std::filesystem::exists(presetsDirPath)) SKIP("Preset dir not found — skipping");
    PresetCatalog catalog;
    REQUIRE(catalog.load(assetsDb(), NgrrLoader::scan(presetsDirPath)));
    REQUIRE(catalog.entries().size() > 1000);

    PresetFilters f;
    f.type = "EQ";
    REQUIRE(catalog.filter(f, PresetSort::AlphabeticalAsc).size() > 0);

    f = PresetFilters{}; f.instrument = "Guitar";
    REQUIRE(catalog.filter(f, PresetSort::AlphabeticalAsc).size() > 0);

    f = PresetFilters{}; f.character = "Clean";
    REQUIRE(catalog.filter(f, PresetSort::AlphabeticalAsc).size() > 0);

    f = PresetFilters{}; f.genre = "Rock";
    REQUIRE(catalog.filter(f, PresetSort::AlphabeticalAsc).size() > 0);

    auto tagged = [&](PresetDimension d){ std::size_t n=0; for (const auto& e: catalog.entries()) if(!e.tags(d).empty()) ++n; return n; };
    REQUIRE(tagged(PresetDimension::Instrument) > 0);
    REQUIRE(tagged(PresetDimension::Type) > 0);
    REQUIRE(tagged(PresetDimension::Character) > 0);
    REQUIRE(tagged(PresetDimension::Amp) > 0);
    REQUIRE(tagged(PresetDimension::Genre) > 0);
    REQUIRE(tagged(PresetDimension::Author) > 0);
}

TEST_CASE("Sorting puts empty amp/author tags last") {
    PresetCatalog catalog;
    const std::vector<std::string> paths = {
        "C:/presets/Zeta.ngrr", "C:/presets/Alpha.ngrr", "C:/presets/Mid.ngrr"
    };
    if (skipIfNoTestData()) SKIP("RIG_TEST_DATA_DIR not set — skipping sorting test");
    catalog.load(assetsDb(), paths);
    auto sorted = catalog.filter(PresetFilters{}, PresetSort::ByAmp);
    REQUIRE(sorted.size() == 3);
    REQUIRE(sorted.front()->name == "Alpha");
}

TEST_CASE("PresetCatalog exposes non-empty tag lists for all 6 categories and filters by real tags") {
    if (skipIfNoTestData()) SKIP("RIG_TEST_DATA_DIR not set — skipping tag list test");
    const std::string presetsDirPath = presetsDir();
    if (!std::filesystem::exists(presetsDirPath)) SKIP("Preset dir not found — skipping");
    PresetCatalog catalog;
    REQUIRE(catalog.load(assetsDb(), NgrrLoader::scan(presetsDirPath)));

    const std::vector<std::string> canonInstruments = {"Bass","Drums","Guitar","Keys","Mixbus","Pads","Piano","Sequence/Loop","Special FX","Synth","Vocal"};
    const std::vector<std::string> canonTypes = {"Amps & Cabinets","Character","Delay","Distortion","Dynamics","EQ","Filter","Mix Chain","Modulation","Pitch","Reverb","Specialized"};
    const std::vector<std::string> canonCharacters = {"Clean","Colored","Complex","Creative","Dissonant","Distorted","Evolving","Mash-Up","Mixing","Modulated","Pitched","Plucks","Re-Sample","Rhythmic","Spacious","Special FX"};
    const std::vector<std::string> canonAmps = {"AC Box","AC Box XV","Bass Invader","Bass Pro","Bass Rage","Chicago","Citrus","Cool Plex","Fire Breather","Fire Seeker","Gratifier","High White","Hot Plex","Hot Solo +","Jazz Amp","Jump","Lead 800","Plex","Rammfire","Reverb Delight","Super Fast 100","Twang Reverb","Tweed Delight","Tweedman","Ultrasonic","Van 51"};
    const std::vector<std::string> canonGenres = {"Alternative","Ambient","Blues","Cinematic","Country","Electronica","Experimental","Funk & Soul","Hip Hop","Lofi","Metal","Pop","Rock","Stoner"};
    const std::vector<std::string> canonArtists = {"ACE (Skunk Anansie)","AYA","Alexander Dietz (HSB)","Andrew Bolooki","Bazzazian","Bernth","Bill Gould(FaithNoMore)","Bradford Cox","Brent Paschke (N.E.R.D)","Brian Cohen (Selva)","Dana Ruh","DannyBoyStyles","Derek Wells","Eric Krasno","Fennesz","Florent Garcia","Jens Bogren","Jesse C. (Maroon 5)","Joel Shearer","Justus West","Kerry McCoy (Deafheaven)","Kristian Kohle","Low Leaf","Michael Uzowuru","Nabihah Iqbal","Pete Thorn","Phil Collen (Def Leppard)","Rachel Eckroth","Richard Z. Kruspe","Rob Bisel","Swagg R'Celious","Tim Lefebvre","Vernon Reid","Yuyoyuppe","Yvette Young","Zola Jesus","方德-STOLEN秘密行动"};

    REQUIRE(catalog.values(PresetDimension::Instrument) == canonInstruments);
    REQUIRE(catalog.values(PresetDimension::Type) == canonTypes);
    REQUIRE(catalog.values(PresetDimension::Character) == canonCharacters);
    REQUIRE(catalog.values(PresetDimension::Amp) == canonAmps);
    REQUIRE(catalog.values(PresetDimension::Genre) == canonGenres);
    REQUIRE(catalog.values(PresetDimension::Author) == canonArtists);

    REQUIRE(catalog.values(PresetDimension::Instrument).size() == 11);
    REQUIRE(catalog.values(PresetDimension::Type).size() == 12);
    REQUIRE(catalog.values(PresetDimension::Character).size() == 16);
    REQUIRE(catalog.values(PresetDimension::Amp).size() == 26);
    REQUIRE(catalog.values(PresetDimension::Genre).size() == 14);
    REQUIRE(catalog.values(PresetDimension::Author).size() == 37);

    {
        PresetFilters f; f.instrument = "Guitar";
        auto found = catalog.filter(f, PresetSort::AlphabeticalAsc);
        REQUIRE(found.size() > 0);
    }
    {
        PresetFilters f; f.character = "Clean";
        auto found = catalog.filter(f, PresetSort::AlphabeticalAsc);
        REQUIRE(found.size() > 0);
    }
    {
        PresetFilters f; f.genre = "Rock";
        auto found = catalog.filter(f, PresetSort::AlphabeticalAsc);
        REQUIRE(found.size() > 0);
    }
}

TEST_CASE("PresetCatalog parses CSV with semicolons, quotes, ampersand, trailing spaces and skips empty tags") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "rigpk_catalog_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    {
        std::ofstream out(dir / "5_Genres.csv", std::ios::binary);
        out << "\"Funk & Soul\";\"Metal\";\"EmptyTag\"\n";
        out << "\"Atmo Git \";\"Heavy Riff\";\"\"\n";
        out << "\"\";\"Another\";\"\"\n";
    }
    {
        std::ofstream out(dir / "1_Input_Sources.csv", std::ios::binary);
        out << "\"Guitar\";\"Bass\"\n";
        out << "\"MyPreset\";\"\"\n";
    }

    PresetCatalog catalog;
    const std::vector<std::string> paths = {
        (dir / "Atmo Git.ngrr").string(),
        (dir / "Heavy Riff.ngrr").string(),
        (dir / "Another.ngrr").string(),
        (dir / "MyPreset.ngrr").string()
    };
    REQUIRE(catalog.load(dir.string(), paths));

    const auto& genres = catalog.values(PresetDimension::Genre);
    REQUIRE(std::find(genres.begin(), genres.end(), "EmptyTag") == genres.end());
    REQUIRE(std::find(genres.begin(), genres.end(), "Funk & Soul") != genres.end());
    REQUIRE(std::find(genres.begin(), genres.end(), "Metal") != genres.end());

    PresetFilters f; f.genre = "Funk & Soul";
    auto found = catalog.filter(f, PresetSort::AlphabeticalAsc);
    REQUIRE(found.size() == 1);
    REQUIRE(found[0]->name == "Atmo Git");

    PresetFilters f2; f2.genre = "Metal";
    auto found2 = catalog.filter(f2, PresetSort::AlphabeticalAsc);
    REQUIRE(found2.size() == 2);

    fs::remove_all(dir, ec);
}
