#include <catch_amalgamated.hpp>

#include "api/RigCommandBus.h"
#include "api/SpscFloatRing.h"
#include "net/Rg01.h"
#include "vst3/GR7NativeApi.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

TEST_CASE("RigJson parses and dumps nested values") {
    RigJson v;
    REQUIRE(RigJson::parse(
        R"({"type":"cmd","op":"preset.load","ts":0,"data":{"path":"a/b.ngrr","n":42,"f":1.5,"b":true,"x":null,"arr":[1,"two"]}})",
        v));
    REQUIRE(v.findString("op") == "preset.load");
    const RigJson* data = v.find("data");
    REQUIRE(data != nullptr);
    REQUIRE(data->findString("path") == "a/b.ngrr");
    REQUIRE(data->findNumber("n") == 42.0);
    REQUIRE(std::fabs(data->findNumber("f") - 1.5) < 1e-12);
    REQUIRE(data->findBool("b"));
    const RigJson* arr = data->find("arr");
    REQUIRE(arr != nullptr);
    REQUIRE(arr->arr.size() == 2);

    RigJson round;
    REQUIRE(RigJson::parse(v.dump(), round));
    REQUIRE(round.findString("op") == "preset.load");
    REQUIRE(round.find("data")->findString("path") == "a/b.ngrr");

    RigJson bad;
    REQUIRE_FALSE(RigJson::parse("{not json", bad));
    REQUIRE_FALSE(RigJson::parse("", bad));
    REQUIRE_FALSE(RigJson::parse("[1,2", bad));

    RigJson esc;
    REQUIRE(RigJson::parse("\"a\\n\\u0041\\u0416\"", esc));
    REQUIRE(esc.str == std::string("a\nA\xd0\x96"));
}

TEST_CASE("RG01 framing matches net_proto.py layout") {
    const std::string payload = R"({"type":"ping","data":{"seq":7}})";
    const std::string packed = rg01Pack(payload);
    REQUIRE(packed.size() == 8 + payload.size());
    REQUIRE(packed.compare(0, 4, "RG01") == 0);
    const unsigned len = static_cast<unsigned char>(packed[4]) |
                         (static_cast<unsigned char>(packed[5]) << 8) |
                         (static_cast<unsigned char>(packed[6]) << 16) |
                         (static_cast<unsigned char>(packed[7]) << 24);
    REQUIRE(len == payload.size());

    std::string out;
    std::size_t consumed = 0;
    REQUIRE(rg01Unpack(packed, out, consumed));
    REQUIRE(out == payload);
    REQUIRE(consumed == packed.size());

    // Incomplete frame: no consumption (buffer kept by caller).
    const std::string partial = packed.substr(0, 10);
    REQUIRE_FALSE(rg01Unpack(partial, out, consumed));
    REQUIRE(consumed == 0);
    REQUIRE_FALSE(rg01Unpack("XXXX" + packed.substr(4), out, consumed));

    // Two frames back to back.
    const std::string two = packed + packed;
    REQUIRE(rg01Unpack(two, out, consumed));
    REQUIRE(two.substr(consumed) == packed);
}

TEST_CASE("base64 and s16 conversion roundtrip audio payloads") {
    std::string bytes;
    for (int i = 0; i < 768; ++i) bytes += static_cast<char>(i % 251);
    REQUIRE(base64Decode(base64Encode(bytes.data(), bytes.size())) == bytes);
    REQUIRE(base64Encode("Man", 3) == "TWFu");
    REQUIRE(base64Encode("Ma", 2) == "TWE=");
    REQUIRE(base64Encode("M", 1) == "TQ==");
    REQUIRE(s16ToFloat(32767) > 0.999f);
    REQUIRE(s16ToFloat(-32768) == -1.0f);
    REQUIRE(floatToS16(0.0f) == 0);
    REQUIRE(floatToS16(2.0f) == 32767);
    REQUIRE(floatToS16(-2.0f) == -32767);
}

TEST_CASE("SpscFloatRing wraps, drops on overflow, keeps order") {
    SpscFloatRing ring;
    float in[8] = {0.f, 1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f};
    REQUIRE(ring.write(in, 8) == 8);
    float out[8]{};
    REQUIRE(ring.read(out, 4) == 4);
    REQUIRE(out[0] == 0.0f);
    REQUIRE(out[3] == 3.0f);
    REQUIRE(ring.availableRead() == 4);
    REQUIRE(ring.readStereo(out, 2) == 2);
    REQUIRE(out[0] == 4.0f);
    REQUIRE(ring.availableRead() == 0);
    REQUIRE(ring.read(out, 4) == 0);

    SpscFloatRing tiny;
    std::vector<float> big(SpscFloatRing::kCapacity + 100, 0.5f);
    REQUIRE(tiny.write(big.data(), big.size()) == SpscFloatRing::kCapacity);
    REQUIRE(tiny.dropped() == 100);
    REQUIRE(tiny.availableWrite() == 0);
}

namespace {
RigBusHandlers stubHandlers(std::string& loadedPath, int& steps, bool& captured, bool& gate) {
    RigBusHandlers h;
    h.listPresets = [] {
        return std::vector<std::pair<std::string, std::string>>{
            {"Alpha", "E:/presets/Alpha.ngrr"}, {"Beta", "E:/presets/Beta.ngrr"}};
    };
    h.currentPresetPath = [] { return std::string("E:/presets/Alpha.ngrr"); };
    h.loadPreset = [&](const std::string& p) { loadedPath = p; return true; };
    h.stepPreset = [&](int dir) { steps += dir; return true; };
    h.shufflePreset = [&] { loadedPath = "shuffled"; return true; };
    h.captureState = [&] { captured = true; return true; };
    h.getToggle = [&](const std::string& name) { return name == "gate" ? gate : false; };
    h.setToggle = [&](const std::string& name, bool on, const std::string&) {
        if (name == "gate") gate = on;
    };
    h.inputModeName = [] { return std::string("Stereo"); };
    return h;
}

bool replyOk(const std::string& replyJson) {
    RigJson v;
    return RigJson::parse(replyJson, v) && v.find("data") && v.find("data")->findBool("ok");
}
}  // namespace

TEST_CASE("RigCommandBus dispatches preset/engine commands") {
    std::string loadedPath;
    int steps = 0;
    bool captured = false;
    bool gate = false;
    RigCommandBus bus(nullptr, nullptr);
    auto h = stubHandlers(loadedPath, steps, captured, gate);

    // preset.list with current marker.
    std::string reply = bus.executeJson(
        R"({"type":"cmd","op":"preset.list","data":{}})", h);
    REQUIRE(replyOk(reply));
    {
        RigJson v;
        REQUIRE(RigJson::parse(reply, v));
        const RigJson* arr = v.find("data")->find("value")->find("presets");
        REQUIRE(arr != nullptr);
        REQUIRE(arr->arr.size() == 2);
        REQUIRE(arr->arr[0].findBool("current"));
        REQUIRE_FALSE(arr->arr[1].findBool("current"));
    }

    // preset.load on a missing file must fail honestly.
    reply = bus.executeJson(
        R"({"type":"cmd","op":"preset.load","data":{"path":"E:/nope/Missing.ngrr"}})", h);
    REQUIRE_FALSE(replyOk(reply));

    // Legacy alias "state" returns the state dict as value.
    // engine.state is lightweight (no full preset list); preset.list carries the full catalog.
    reply = bus.executeJson(R"({"type":"cmd","op":"state","data":{}})", h);
    REQUIRE(replyOk(reply));
    {
        RigJson v;
        REQUIRE(RigJson::parse(reply, v));
        const RigJson* value = v.find("data")->find("value");
        REQUIRE(value != nullptr);
        REQUIRE(value->find("preset") != nullptr);
        REQUIRE(value->find("preset_count") != nullptr);
        REQUIRE(value->findNumber("preset_count") == 2.0);
        REQUIRE(value->findString("input_mode") == "Stereo");
    }

    // engine.set_toggle goes through the handler, unknown op errors.
    reply = bus.executeJson(
        R"({"type":"cmd","op":"engine.set_toggle","data":{"toggle":"gate","on":true}})", h);
    REQUIRE(replyOk(reply));
    REQUIRE(gate);
    reply = bus.executeJson(R"({"type":"cmd","op":"no.such.op","data":{}})", h);
    REQUIRE_FALSE(replyOk(reply));

    // param ops without a host fail cleanly instead of crashing.
    reply = bus.executeJson(R"({"type":"cmd","op":"param.list","data":{}})", h);
    REQUIRE_FALSE(replyOk(reply));
    reply = bus.executeJson(
        R"({"type":"cmd","op":"param.set","data":{"id":260,"value":0.5}})", h);
    REQUIRE_FALSE(replyOk(reply));

    // Typed UI helpers share the same executors.
    REQUIRE(bus.presetNext(h));
    REQUIRE(bus.presetPrev(h));
    REQUIRE(steps == 0);
    REQUIRE(bus.presetCapture(h));
    REQUIRE(captured);
    REQUIRE_FALSE(bus.paramSet(260, 0.5));
}

TEST_CASE("RigCommandBus async queue executes on pump") {
    std::string loadedPath;
    int steps = 0;
    bool captured = false;
    bool gate = false;
    RigCommandBus bus(nullptr, nullptr);
    auto h = stubHandlers(loadedPath, steps, captured, gate);

    std::string producedReply;
    std::thread producer([&] {
        producedReply = bus.submitAndWait(
            R"({"type":"cmd","op":"preset.shuffle","data":{}})", 5000);
    });
    // Pump until the producer finishes (bounded).
    for (int i = 0; i < 200 && bus.pendingCount() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(bus.pendingCount() == 1);
    bus.pump(h);
    producer.join();
    REQUIRE(replyOk(producedReply));
    REQUIRE(loadedPath == "shuffled");
}

TEST_CASE("GR7NativeApi assembles -in- state from .ngrr LMX payload") {
    const char* envDir = std::getenv("RIG_TEST_DATA_DIR");
    if (!envDir || !*envDir) {
        SKIP("RIG_TEST_DATA_DIR not set — skipping state assembly test");
    }
    const std::string base(envDir);
    const std::string templatePath = base + "/assets/preset_states/5th_Doom_7bbe98753d8d0718.vst3state";
    const std::string ngrrPath = base + "/plugins/presets7/Guitar Rig 7/Rack Presets/60s Crunch.ngrr";
    std::ifstream tIn(templatePath, std::ios::binary);
    if (!tIn || !std::ifstream(ngrrPath, std::ios::binary)) {
        SKIP("Test assets not found under RIG_TEST_DATA_DIR — skipping");
    }
    const std::string templ((std::istreambuf_iterator<char>(tIn)),
                            std::istreambuf_iterator<char>());

    std::string assembled;
    REQUIRE(GR7NativeApi::assembleStateFromNgrr(ngrrPath, templ, assembled));
    REQUIRE(assembled.size() > 4000);
    REQUIRE(assembled.compare(0, 4, "-in-") == 0);
    REQUIRE(assembled.compare(8, 37, "#NI#CS#Document##NI#SoundShell#Sound#") == 0);
    // The prst chunk must be a real zlib stream (78 da header), not a
    // stored-block stream (NI's headless reader rejects stored blocks).
    REQUIRE(assembled.find(std::string("\x78\xda", 2)) != std::string::npos);
    REQUIRE(assembled.find("tsrpbilz") != std::string::npos);  // reversed "zlibprst"

    // Chunk stream must tile the file exactly (header 60 + chunks).
    std::size_t off = 60;
    int chunks = 0;
    while (off + 24 <= assembled.size()) {
        REQUIRE(assembled.compare(off, 4, "atad") == 0);
        const auto u32 = [&](std::size_t at) {
            const auto* p = reinterpret_cast<const unsigned char*>(assembled.data() + at);
            return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                   (static_cast<std::uint32_t>(p[2]) << 16) |
                   (static_cast<std::uint32_t>(p[3]) << 24);
        };
        const std::uint32_t compLen = u32(off + 16);
        off += 24 + compLen;
        ++chunks;
    }
    REQUIRE(off == assembled.size());
    REQUIRE(chunks == 5);

    // Garbage template is rejected, missing file is rejected.
    std::string unused;
    REQUIRE_FALSE(GR7NativeApi::assembleStateFromNgrr(ngrrPath, "not a state", unused));
    REQUIRE_FALSE(GR7NativeApi::assembleStateFromNgrr("E:/nope/Missing.ngrr", templ, unused));
}


TEST_CASE("RigCommandBus supports vguitar, metronome, toggle_favorite and enriched state") {
    RigCommandBus bus(nullptr, nullptr);
    RigBusHandlers h;
    std::string favPath;
    bool favState = false;
    h.listPresets = [&]() { return std::vector<std::pair<std::string,std::string>>{{"P1","C:/p1.ngrr"},{"P2","C:/p2.ngrr"}}; };
    h.currentPresetPath = [&]() { return std::string("C:/p1.ngrr"); };
    h.isFavorite = [&](const std::string& p) { return favState && p == "C:/p1.ngrr"; };
    h.toggleFavorite = [&](const std::string& p) { favPath = p; favState = !favState; return favState; };
    h.presetTags = [&](const std::string& path, const std::string& cat) -> std::vector<std::string> {
        if (path == "C:/p1.ngrr" && cat == "amp") return {"Lead 800"};
        if (path == "C:/p1.ngrr" && cat == "genre") return {"Rock"};
        return {};
    };
    h.getToggle = [&](const std::string& name) { if (name=="bypass") return false; if (name=="gate") return true; return false; };
    h.inputModeName = [&]() { return std::string("Stereo"); };
    h.inputGainDb = [&]() { return -6.0; };
    h.outputGainDb = [&]() { return -1.5; };
    bool metSet=false; bool tapped=false;
    h.setMetronome = [&](const RigJson&) { metSet = true; };
    h.tapMetronome = [&]() { tapped = true; };
    h.metronomeState = [&]() { RigJson m=RigJson::makeObject(); m.set("enabled", RigJson::makeBool(true)); m.set("bpm", RigJson::makeNumber(120)); m.set("beatsPerBar", RigJson::makeNumber(4)); m.set("volume", RigJson::makeNumber(0.5)); return m; };
    h.tunerState = [&]() { RigJson t=RigJson::makeObject(); t.set("active", RigJson::makeBool(true)); t.set("hz", RigJson::makeNumber(440.0)); t.set("note", RigJson::makeString("A")); t.set("octave", RigJson::makeNumber(4)); t.set("cents", RigJson::makeNumber(0.0)); return t; };
    h.telemetryState = [&]() { RigJson t=RigJson::makeObject(); t.set("rttMs", RigJson::makeNumber(12.0)); t.set("jitterMs", RigJson::makeNumber(2.0)); t.set("packetLossPct", RigJson::makeNumber(0.0)); t.set("bitrateKbps", RigJson::makeNumber(128.0)); t.set("routeMode", RigJson::makeString("LAN Direct")); return t; };

    RigJson v;

    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"preset.toggle_favorite","data":{"path":"C:/p1.ngrr"}})", h), v));
    REQUIRE(v.find("data")->findBool("ok"));
    REQUIRE(v.find("data")->find("value")->findBool("favorite") == true);

    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"preset.list","data":{}})", h), v));
    REQUIRE(v.find("data")->findBool("ok"));
    const auto* presets = v.find("data")->find("value")->find("presets");
    REQUIRE(presets != nullptr);
    REQUIRE(presets->arr.size() == 2);
    REQUIRE(presets->arr[0].findBool("favorite") == true);
    REQUIRE(presets->arr[0].find("amp")->arr.size() == 1);
    REQUIRE(presets->arr[0].find("amp")->arr[0].str == "Lead 800");

    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"vguitar.note_on","data":{"stringIdx":0,"fret":5,"midiPitch":69,"velocity":0.8}})", h), v));
    REQUIRE_FALSE(v.find("data")->findBool("ok"));
    REQUIRE(v.find("data")->findString("code") == "NO_ENGINE");

    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"metronome.set","data":{"enabled":true,"bpm":100}})", h), v));
    REQUIRE(v.find("data")->findBool("ok"));
    REQUIRE(metSet);
    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"metronome.tap","data":{}})", h), v));
    REQUIRE(v.find("data")->findBool("ok"));
    REQUIRE(tapped);

    REQUIRE(RigJson::parse(bus.executeJson(R"({"type":"cmd","op":"engine.state","data":{}})", h), v));
    REQUIRE(v.find("data")->findBool("ok"));
    const auto* st = v.find("data")->find("value");
    REQUIRE(st != nullptr);
    REQUIRE(st->findNumber("inputDb") <= 0.0);
    REQUIRE(st->find("tuner_state")->findString("note") == "A");
    REQUIRE(st->find("metronome")->findNumber("bpm") == 120.0);
    REQUIRE(st->find("telemetry")->findString("routeMode") == "LAN Direct");
    REQUIRE(st->find("preset")->findBool("favorite") == true);
}
