#include "api/RigCommandBus.h"

#include "audio/AudioEngine.h"
#include "vst3/GR7NativeApi.h"
#include "vst3/Vst3Host.h"

#include <chrono>
#include <filesystem>
#include <unordered_set>

RigCommandBus::ExecResult RigCommandBus::makeFail(std::string message, const char* code) {
    ExecResult r;
    r.ok = false;
    r.error = std::move(message);
    r.code = code;
    return r;
}

RigCommandBus::ExecResult RigCommandBus::makeOk(RigJson value) {
    ExecResult r;
    r.ok = true;
    r.value = std::move(value);
    return r;
}

namespace {
enum class PresetTagMode { None, Full, Compact };
RigJson presetEntry(const std::string& name, const std::string& path, bool current,
                    bool favorite = false, const RigBusHandlers* h = nullptr,
                    PresetTagMode tagMode = PresetTagMode::Full) {
    RigJson entry = RigJson::makeObject();
    entry.set("name", RigJson::makeString(name));
    entry.set("path", RigJson::makeString(path));
    entry.set("current", RigJson::makeBool(current));
    entry.set("favorite", RigJson::makeBool(favorite));
    if (tagMode == PresetTagMode::None || !h || !h->presetTags) return entry;
    // 6 categories (synchronized with PC catalog)
    auto setCat = [&](const char* fullKey, const char* compactKey, const char* catKey) {
        RigJson arr = RigJson::makeArray();
        for (const auto& v : h->presetTags(path, catKey)) arr.push(RigJson::makeString(v));
        if (arr.arr.empty()) return; // omit empty to keep frames compact
        entry.set((tagMode == PresetTagMode::Compact) ? compactKey : fullKey, std::move(arr));
    };
    setCat("instrument", "i", "instrument");
    setCat("type",       "t", "type");
    setCat("character",  "c", "character");
    setCat("amp",        "a", "amp");
    setCat("genre",      "g", "genre");
    setCat("author",     "u", "author");
    return entry;
}

}  // namespace

// ---------------------------------------------------------------- executors

RigCommandBus::ExecResult RigCommandBus::execPresetList(const RigBusHandlers& h) {
    RigJson value = RigJson::makeObject();
    RigJson arr = RigJson::makeArray();
    const std::string current = h.currentPresetPath ? h.currentPresetPath() : std::string{};
    std::vector<std::string> allInstrument, allType, allCharacter, allAmp, allGenre, allAuthor;
    if (h.listPresets) {
        const auto list = h.listPresets();
        const bool large = list.size() > 200;
        // collect category dictionaries once (compact, for phone filters)
        auto collect = [&](const char* catKey, std::vector<std::string>& out) {
            if (!h.presetTags) return;
            // gather from a small sample by asking tags for each preset? no - presetTags returns per preset.
            // Instead collect unique tags seen across presets (cheap enough; done once per list call).
            std::vector<std::string> seen;
            // We'll fill after loop; placeholder.
            (void)catKey; (void)out;
        };
        (void)collect;
        std::unordered_set<std::string> seenI, seenT, seenC, seenA, seenG, seenU;
        for (const auto& kv : list) {
            const bool fav = h.isFavorite ? h.isFavorite(kv.second) : false;
            const auto mode = large ? PresetTagMode::Compact : PresetTagMode::Full;
            arr.push(presetEntry(kv.first, kv.second, kv.second == current, fav, &h, mode));
            if (h.presetTags) {
                for (const auto& v : h.presetTags(kv.second, "instrument")) if (seenI.insert(v).second) allInstrument.push_back(v);
                for (const auto& v : h.presetTags(kv.second, "type"))       if (seenT.insert(v).second) allType.push_back(v);
                for (const auto& v : h.presetTags(kv.second, "character"))  if (seenC.insert(v).second) allCharacter.push_back(v);
                for (const auto& v : h.presetTags(kv.second, "amp"))        if (seenA.insert(v).second) allAmp.push_back(v);
                for (const auto& v : h.presetTags(kv.second, "genre"))      if (seenG.insert(v).second) allGenre.push_back(v);
                for (const auto& v : h.presetTags(kv.second, "author"))     if (seenU.insert(v).second) allAuthor.push_back(v);
            }
        }
    }
    value.set("presets", std::move(arr));
    value.set("current", RigJson::makeString(current));
    value.set("count", RigJson::makeNumber(static_cast<double>(value.find("presets")->arr.size())));
    // Compact category dictionary for phone filters
    auto setCats = [&](const char* key, const std::vector<std::string>& vals) {
        RigJson a = RigJson::makeArray(); for (const auto& v : vals) a.push(RigJson::makeString(v)); return a;
    };
    RigJson cats = RigJson::makeObject();
    cats.set("instrument", setCats("instrument", allInstrument));
    cats.set("type",       setCats("type", allType));
    cats.set("character",  setCats("character", allCharacter));
    cats.set("amp",        setCats("amp", allAmp));
    cats.set("genre",      setCats("genre", allGenre));
    cats.set("author",     setCats("author", allAuthor));
    value.set("categories", std::move(cats));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execPresetLoad(const std::string& path,
                                                        const RigBusHandlers& h) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec))
        return makeFail("preset file not found: " + path, "NOT_FOUND");
    if (!h.loadPreset) return makeFail("no preset loader bound", "NO_HANDLER");
    bool cachedBefore = false;
    if (host_) {
        GR7NativeApi api(*host_);
        cachedBefore = api.hasCachedState(path);
    }
    const bool loaded = h.loadPreset(path);
    // Branch A assembly may have created the cache during the load;
    // needs_capture reflects the final honesty check, not the pre-state.
    bool cachedAfter = cachedBefore;
    if (host_) {
        GR7NativeApi api(*host_);
        cachedAfter = api.hasCachedState(path);
    }
    RigJson value = RigJson::makeObject();
    value.set("path", RigJson::makeString(path));
    value.set("loaded", RigJson::makeBool(loaded));
    value.set("cached", RigJson::makeBool(cachedAfter));
    value.set("assembled", RigJson::makeBool(cachedAfter && !cachedBefore));
    value.set("needs_capture", RigJson::makeBool(!cachedAfter));
    if (!cachedAfter)
        value.set("hint", RigJson::makeString(
                              "no .vst3state cache: open NI Full, click the preset in the "
                              "NI browser, it will auto-capture and return to Rack"));
    if (loaded) return makeOk(std::move(value));
    return makeFail("preset load path was not initiated: " + path, "LOAD_FAILED");
}

RigCommandBus::ExecResult RigCommandBus::execPresetStep(int dir, const RigBusHandlers& h) {
    if (!h.stepPreset) return makeFail("no preset stepper bound", "NO_HANDLER");
    RigJson value = RigJson::makeObject();
    value.set("stepped", RigJson::makeBool(h.stepPreset(dir)));
    const std::string current = h.currentPresetPath ? h.currentPresetPath() : std::string{};
    value.set("current", RigJson::makeString(current));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execPresetShuffle(const RigBusHandlers& h) {
    if (!h.shufflePreset) return makeFail("no shuffle handler bound", "NO_HANDLER");
    RigJson value = RigJson::makeObject();
    value.set("shuffled", RigJson::makeBool(h.shufflePreset()));
    const std::string current = h.currentPresetPath ? h.currentPresetPath() : std::string{};
    value.set("current", RigJson::makeString(current));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execPresetCapture(const RigBusHandlers& h) {
    if (!h.captureState) return makeFail("no capture handler bound", "NO_HANDLER");
    RigJson value = RigJson::makeObject();
    value.set("captured", RigJson::makeBool(h.captureState()));
    const std::string current = h.currentPresetPath ? h.currentPresetPath() : std::string{};
    value.set("current", RigJson::makeString(current));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execParamList() {
    if (!host_) return makeFail("no Vst3Host bound", "NO_HOST");
    RigJson arr = RigJson::makeArray();
    for (const auto& e : host_->parameterCache()) {
        // Dynamic rack parameters (17..256) plus master section (256..260).
        if (e.id < 17 || e.id > 260) continue;
        RigJson entry = RigJson::makeObject();
        entry.set("id", RigJson::makeNumber(static_cast<double>(e.id)));
        entry.set("title", RigJson::makeString(e.title));
        entry.set("unit_id", RigJson::makeNumber(static_cast<double>(e.unitId)));
        entry.set("value", RigJson::makeNumber(host_->getParameter(e.id)));
        entry.set("value_string", RigJson::makeString(host_->paramValueString(e.id)));
        entry.set("master", RigJson::makeBool(e.id >= 256));
        arr.push(std::move(entry));
    }
    RigJson value = RigJson::makeObject();
    value.set("params", std::move(arr));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execParamGet(std::uint32_t id) {
    if (!host_) return makeFail("no Vst3Host bound", "NO_HOST");
    RigJson value = RigJson::makeObject();
    value.set("id", RigJson::makeNumber(static_cast<double>(id)));
    value.set("value", RigJson::makeNumber(host_->getParameter(id)));
    value.set("value_string", RigJson::makeString(host_->paramValueString(id)));
    return makeOk(std::move(value));
}

RigCommandBus::ExecResult RigCommandBus::execParamSet(std::uint32_t id, double value) {
    if (!host_) return makeFail("no Vst3Host bound", "NO_HOST");
    const bool applied = host_->setParameter(id, value);
    RigJson out = RigJson::makeObject();
    out.set("id", RigJson::makeNumber(static_cast<double>(id)));
    out.set("value", RigJson::makeNumber(value));
    out.set("applied", RigJson::makeBool(applied));
    if (applied) return makeOk(std::move(out));
    return makeFail("setParameter rejected id " + std::to_string(id), "PARAM_REJECTED");
}

RigJson RigCommandBus::buildEngineState(const RigBusHandlers& h) {
    RigJson state = RigJson::makeObject();
    const std::string current = h.currentPresetPath ? h.currentPresetPath() : std::string{};
    RigJson preset = RigJson::makeObject();
    preset.set("path", RigJson::makeString(current));
    preset.set("name", RigJson::makeString(std::filesystem::path(current).stem().string()));
    preset.set("favorite", RigJson::makeBool(h.isFavorite ? h.isFavorite(current) : false));
    state.set("preset", std::move(preset));

    // Full preset list is served by preset.list (can be large). engine.state keeps a lightweight summary.
    int presetCount = 0;
    if (h.listPresets) {
        for (const auto& kv : h.listPresets()) { (void)kv; ++presetCount; }
    }
    state.set("preset_count", RigJson::makeNumber(static_cast<double>(presetCount)));

    RigJson modules = RigJson::makeArray();
    if (host_) {
        GR7NativeApi api(*host_);
        for (const auto& m : api.getCurrentRackModules()) {
            RigJson entry = RigJson::makeObject();
            entry.set("name", RigJson::makeString(m.name));
            entry.set("slot_index", RigJson::makeNumber(static_cast<double>(m.slotIndex)));
            entry.set("bypass", RigJson::makeBool(m.bypass));
            entry.set("enabled", RigJson::makeBool(!m.bypass));
            entry.set("param_id_min", RigJson::makeNumber(static_cast<double>(m.paramIdMin)));
            entry.set("param_id_max", RigJson::makeNumber(static_cast<double>(m.paramIdMax)));
            modules.push(std::move(entry));
        }
    }
    state.set("modules", std::move(modules));

    auto toggle = [&](const char* name, bool fallback) {
        return (h.getToggle && h.getToggle(name)) || (!h.getToggle && fallback);
    };
    state.set("bypass", RigJson::makeBool(toggle("bypass", false)));
    state.set("test_tone", RigJson::makeBool(toggle("test_tone", false)));
    state.set("gate", RigJson::makeBool(engine_ ? engine_->gateEnabled() : toggle("gate", false)));
    state.set("gate_threshold_db",
              RigJson::makeNumber(engine_ ? engine_->gateThresholdDb() : -40.0));
    state.set("limiter", RigJson::makeBool(engine_ ? engine_->limiterEnabled() : toggle("limiter", false)));
    state.set("audio_engine", RigJson::makeBool(toggle("audio_engine", engine_ && engine_->isRunning())));
    state.set("ni_full", RigJson::makeBool(toggle("ni_full", false)));
    state.set("tuner", RigJson::makeBool(toggle("tuner", false)));
    state.set("input_mode", RigJson::makeString(h.inputModeName
                                                    ? h.inputModeName()
                                                    : std::string(engine_ ? "Stereo" : "")));
    state.set("input_peak", RigJson::makeNumber(engine_ ? engine_->inputPeak().load() : 0.0));
    state.set("output_peak", RigJson::makeNumber(engine_ ? engine_->outputPeak().load() : 0.0));
    const double inDb = engine_ ? engine_->inputLevelDb().load() : -80.0;
    const double outDb = engine_ ? engine_->outputLevelDb().load() : -80.0;
    state.set("input_level_db", RigJson::makeNumber(inDb));
    state.set("output_level_db", RigJson::makeNumber(outDb));
    state.set("inputDb", RigJson::makeNumber(inDb));
    state.set("outputDb", RigJson::makeNumber(outDb));
    state.set("clipping", RigJson::makeBool(engine_ && (engine_->inputPeak().load() >= 0.999f || engine_->outputPeak().load() >= 0.999f)));
    state.set("cpu_percent", RigJson::makeNumber(engine_ ? engine_->loadPercent().load() : 0.0));
    state.set("phone_audio_active", RigJson::makeBool(phoneAudioActive()));
    state.set("audio_running", RigJson::makeBool(engine_ && engine_->isRunning()));
    state.set("input_gain_db", RigJson::makeNumber(h.inputGainDb ? h.inputGainDb() : 0.0));
    state.set("output_gain_db", RigJson::makeNumber(h.outputGainDb ? h.outputGainDb() : 0.0));

    // Tuner / metronome / telemetry (for phone UI)
    if (h.tunerState) state.set("tuner_state", h.tunerState());
    else {
        RigJson t = RigJson::makeObject(); t.set("active", RigJson::makeBool(toggle("tuner", false))); t.set("hz", RigJson::makeNumber(0.0)); t.set("note", RigJson::makeString("")); t.set("octave", RigJson::makeNumber(0)); t.set("cents", RigJson::makeNumber(0.0));
        state.set("tuner_state", t);
    }
    if (h.metronomeState) state.set("metronome", h.metronomeState());
    else { RigJson m = RigJson::makeObject(); m.set("enabled", RigJson::makeBool(false)); m.set("bpm", RigJson::makeNumber(120)); m.set("beatsPerBar", RigJson::makeNumber(4)); m.set("volume", RigJson::makeNumber(0.5)); state.set("metronome", m); }
    if (h.telemetryState) state.set("telemetry", h.telemetryState());
    else { RigJson tel = RigJson::makeObject(); tel.set("rttMs", RigJson::makeNumber(0)); tel.set("jitterMs", RigJson::makeNumber(0)); tel.set("packetLossPct", RigJson::makeNumber(0)); tel.set("bitrateKbps", RigJson::makeNumber(0)); tel.set("routeMode", RigJson::makeString("LAN Direct")); state.set("telemetry", tel); }

    return state;
}

RigCommandBus::ExecResult RigCommandBus::execEngineState(const RigBusHandlers& h) {
    return makeOk(buildEngineState(h));
}

RigCommandBus::ExecResult RigCommandBus::execSetToggle(const RigJson& data,
                                                       const RigBusHandlers& h) {
    std::string name = data.findString("toggle");
    if (name.empty()) name = data.findString("name");
    const bool on = data.findBool("on", true);
    const std::string value = data.findString("value");
    if (name.empty()) return makeFail("missing toggle name", "BAD_REQUEST");

    // numeric gain controls
    if (name == "input_gain_db" || name == "inputGainDb") {
        const double db = data.findNumber("db", data.findNumber("value", 0.0));
        if (h.setInputGainDb) h.setInputGainDb(db);
        RigJson out = RigJson::makeObject(); out.set("toggle", RigJson::makeString(name)); out.set("db", RigJson::makeNumber(db));
        return makeOk(std::move(out));
    }
    if (name == "output_gain_db" || name == "outputGainDb") {
        const double db = data.findNumber("db", data.findNumber("value", 0.0));
        if (h.setOutputGainDb) h.setOutputGainDb(db);
        RigJson out = RigJson::makeObject(); out.set("toggle", RigJson::makeString(name)); out.set("db", RigJson::makeNumber(db));
        return makeOk(std::move(out));
    }

    if (!h.setToggle) return makeFail("no toggle handler bound", "NO_HANDLER");
    h.setToggle(name, on, value);
    RigJson out = RigJson::makeObject();
    out.set("toggle", RigJson::makeString(name));
    bool state = on;
    if (name == "input_mode") {
        out.set("value", RigJson::makeString(h.inputModeName ? h.inputModeName() : value));
    } else {
        if (h.getToggle) state = h.getToggle(name);
        out.set("on", RigJson::makeBool(state));
    }
    return makeOk(std::move(out));
}

std::string RigCommandBus::makeReply(const std::string& op, const ExecResult& result) {
    RigJson reply = RigJson::makeObject();
    reply.set("type", RigJson::makeString("rep"));
    reply.set("op", RigJson::makeString(op));
    reply.set("ts", RigJson::makeNumber(0));
    RigJson data = RigJson::makeObject();
    data.set("ok", RigJson::makeBool(result.ok));
    data.set("orig_op", RigJson::makeString(op));
    if (result.ok) {
        data.set("value", result.value);
    } else {
        data.set("code", RigJson::makeString(result.code));
        data.set("message", RigJson::makeString(result.error));
    }
    reply.set("data", std::move(data));
    return reply.dump();
}

std::string RigCommandBus::executeJson(const std::string& cmdJson, const RigBusHandlers& h) {
    RigJson cmd;
    if (!RigJson::parse(cmdJson, cmd) || !cmd.isObject())
        return makeReply("", makeFail("invalid JSON command", "BAD_JSON"));
    const std::string op = cmd.findString("op");
    const RigJson emptyObj = RigJson::makeObject();
    const RigJson* dataPtr = cmd.find("data");
    const RigJson& data = dataPtr ? *dataPtr : emptyObj;
    const auto paramId = [&]() {
        const double id = data.findNumber("id", data.findNumber("param", 0.0));
        return static_cast<std::uint32_t>(id);
    };

    ExecResult result;
    if (op == "preset.list" || op == "presets") {
        result = execPresetList(h);
    } else if (op == "preset.load") {
        result = execPresetLoad(data.findString("path"), h);
    } else if (op == "preset.next") {
        result = execPresetStep(1, h);
    } else if (op == "preset.prev") {
        result = execPresetStep(-1, h);
    } else if (op == "preset.shuffle") {
        result = execPresetShuffle(h);
    } else if (op == "preset.capture_state" || op == "capture_state") {
        result = execPresetCapture(h);
    } else if (op == "preset.toggle_favorite") {
        const std::string path = data.findString("path").empty() ? (h.currentPresetPath ? h.currentPresetPath() : std::string{}) : data.findString("path");
        if (!h.toggleFavorite) { result = makeFail("no favorite handler bound", "NO_HANDLER"); }
        else {
            const bool fav = h.toggleFavorite(path);
            RigJson v = RigJson::makeObject(); v.set("path", RigJson::makeString(path)); v.set("favorite", RigJson::makeBool(fav));
            result = makeOk(std::move(v));
        }
    } else if (op == "param.list") {
        result = execParamList();
    } else if (op == "param.get") {
        result = execParamGet(paramId());
    } else if (op == "param.set") {
        result = execParamSet(paramId(), data.findNumber("value", 0.0));
    } else if (op == "engine.state" || op == "state") {
        result = execEngineState(h);
    } else if (op == "engine.set_toggle") {
        result = execSetToggle(data, h);
    } else if (op == "vguitar.note_on") {
        if (!engine_) { result = makeFail("no audio engine", "NO_ENGINE"); }
        else {
            const int s = static_cast<int>(data.findNumber("stringIdx", data.findNumber("string", 0)));
            const int f = static_cast<int>(data.findNumber("fret", 0));
            const int midi = static_cast<int>(data.findNumber("midiPitch", data.findNumber("midi", 60)));
            const float vel = static_cast<float>(data.findNumber("velocity", 0.85));
            engine_->virtualGuitarNoteOn(s, f, midi, vel);
            RigJson v = RigJson::makeObject(); v.set("ok", RigJson::makeBool(true)); result = makeOk(std::move(v));
        }
    } else if (op == "vguitar.note_off") {
        if (!engine_) { result = makeFail("no audio engine", "NO_ENGINE"); }
        else { engine_->virtualGuitarNoteOff(static_cast<int>(data.findNumber("stringIdx", data.findNumber("string", 0)))); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); result=makeOk(std::move(v)); }
    } else if (op == "vguitar.all_off") {
        if (!engine_) { result = makeFail("no audio engine", "NO_ENGINE"); }
        else { engine_->virtualGuitarAllOff(); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); result=makeOk(std::move(v)); }
    } else if (op == "metronome.set") {
        if (h.setMetronome) { h.setMetronome(data); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); result=makeOk(std::move(v)); }
        else result = makeFail("no metronome handler", "NO_HANDLER");
    } else if (op == "metronome.tap") {
        if (h.tapMetronome) { h.tapMetronome(); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); result=makeOk(std::move(v)); }
        else result = makeFail("no metronome handler", "NO_HANDLER");
    } else if (op == "tuner.set_instrument") {
        const std::string inst = data.findString("instrument");
        if (inst.empty()) { result = makeFail("missing instrument", "BAD_REQUEST"); }
        else if (h.setTunerInstrument) { h.setTunerInstrument(inst); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); v.set("instrument", RigJson::makeString(inst)); result = makeOk(std::move(v)); }
        else result = makeFail("no tuner handler", "NO_HANDLER");
    } else if (op == "tuner.set_tuning") {
        const std::string preset = data.findString("presetId").empty() ? data.findString("preset") : data.findString("presetId");
        if (preset.empty()) { result = makeFail("missing presetId", "BAD_REQUEST"); }
        else if (h.setTunerTuning) { h.setTunerTuning(preset); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); v.set("presetId", RigJson::makeString(preset)); result = makeOk(std::move(v)); }
        else result = makeFail("no tuner handler", "NO_HANDLER");
    } else if (op == "tuner.set_auto") {
        const bool autoMode = data.findBool("auto", data.findBool("on", true));
        if (h.setTunerAuto) { h.setTunerAuto(autoMode); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); v.set("auto", RigJson::makeBool(autoMode)); result = makeOk(std::move(v)); }
        else result = makeFail("no tuner handler", "NO_HANDLER");
    } else if (op == "tuner.select_string") {
        const int idx = static_cast<int>(data.findNumber("stringIndex", data.findNumber("string", -1)));
        if (h.selectTunerString) { h.selectTunerString(idx); RigJson v=RigJson::makeObject(); v.set("ok",RigJson::makeBool(true)); v.set("stringIndex", RigJson::makeNumber((double)idx)); result = makeOk(std::move(v)); }
        else result = makeFail("no tuner handler", "NO_HANDLER");
    } else if (op == "ping") {
        RigJson value = RigJson::makeObject();
        value.set("pong", RigJson::makeBool(true));
        value.set("seq", RigJson::makeNumber(data.findNumber("seq", 0.0)));
        result = makeOk(std::move(value));
    } else if (op == "player") {
        const std::string sub = data.findString("op");
        if (sub == "status" || sub.empty()) {
            result = execEngineState(h);
        } else {
            result = makeFail("player is not available in the C++ host", "UNSUPPORTED");
        }
    } else if (op == "recorder") {
        const std::string sub = data.findString("op");
        if (sub == "files") {
            RigJson value = RigJson::makeObject();
            value.set("files", RigJson::makeArray());
            result = makeOk(std::move(value));
        } else {
            result = makeFail("recorder is not available in the C++ host", "UNSUPPORTED");
        }
    } else {
        result = makeFail("unknown op: " + op, "UNKNOWN_OP");
    }
    return makeReply(op, result);
}

// ---------------------------------------------------------------- typed UI

bool RigCommandBus::presetLoad(const std::string& path, const RigBusHandlers& h) {
    return execPresetLoad(path, h).ok;
}
bool RigCommandBus::presetNext(const RigBusHandlers& h) { return execPresetStep(1, h).ok; }
bool RigCommandBus::presetPrev(const RigBusHandlers& h) { return execPresetStep(-1, h).ok; }
bool RigCommandBus::presetShuffle(const RigBusHandlers& h) { return execPresetShuffle(h).ok; }
bool RigCommandBus::presetCapture(const RigBusHandlers& h) { return execPresetCapture(h).ok; }
bool RigCommandBus::paramSet(std::uint32_t id, double normalized) {
    return execParamSet(id, normalized).ok;
}

// ---------------------------------------------------------------- async queue

void RigCommandBus::submitAsync(std::string cmdJson,
                                std::shared_ptr<std::promise<std::string>> reply) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    queue_.push_back(Pending{std::move(cmdJson), std::move(reply)});
}

std::string RigCommandBus::submitAndWait(const std::string& cmdJson, int timeoutMs) {
    auto promise = std::make_shared<std::promise<std::string>>();
    std::future<std::string> future = promise->get_future();
    submitAsync(cmdJson, promise);
    if (future.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::ready) {
        RigJson cmd;
        const std::string op = RigJson::parse(cmdJson, cmd) ? cmd.findString("op") : std::string{};
        return makeReply(op, makeFail("command timed out waiting for UI pump", "TIMEOUT"));
    }
    return future.get();
}

void RigCommandBus::pump(const RigBusHandlers& handlers) {
    std::deque<Pending> batch;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        batch.swap(queue_);
    }
    for (auto& pending : batch) {
        std::string reply;
        try {
            reply = executeJson(pending.cmdJson, handlers);
        } catch (...) {
            reply = makeReply("", makeFail("command execution exception", "INTERNAL"));
        }
        if (pending.reply) {
            try {
                pending.reply->set_value(reply);
            } catch (...) {
            }
        }
    }
}

void RigCommandBus::setPhoneAudioActive(bool on) {
    phoneActive_.store(on, std::memory_order_relaxed);
    if (engine_) engine_->setPhoneAudioActive(on);
}
