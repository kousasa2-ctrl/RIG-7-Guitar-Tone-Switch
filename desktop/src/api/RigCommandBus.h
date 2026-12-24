#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "api/RigJson.h"
#include "api/SpscFloatRing.h"

class AudioEngine;
class Vst3Host;

// UI-owned operations the bus needs. All callbacks run on the UI thread
// (either called synchronously by UI code or from pump()).
struct RigBusHandlers {
    // (name, path) pairs of the currently filtered preset list.
    std::function<std::vector<std::pair<std::string, std::string>>()> listPresets;
    std::function<std::string()> currentPresetPath;
    std::function<bool(const std::string& path)> loadPreset;
    std::function<bool(int dir)> stepPreset;  // -1 prev, +1 next
    std::function<bool()> shufflePreset;
    std::function<bool()> captureState;
    // Toggle names: bypass, test_tone, gate, limiter, audio_engine, tuner, ni_full.
    std::function<bool(const std::string& name)> getToggle;
    std::function<void(const std::string& name, bool on, const std::string& value)> setToggle;
    std::function<std::string()> inputModeName;  // "L" | "Stereo" | "R"

    // Optional extended handlers (phone/RG01 sync)
    std::function<bool(const std::string& path)> isFavorite;
    std::function<bool(const std::string& path)> toggleFavorite;
    // Returns tags for a preset path by category key: instrument,type,character,amp,genre,author
    std::function<std::vector<std::string>(const std::string& path, const std::string& category)> presetTags;

    // Meter/tuner/metronome telemetry
    std::function<double()> inputGainDb;
    std::function<double()> outputGainDb;
    std::function<void(double db)> setInputGainDb;
    std::function<void(double db)> setOutputGainDb;
    std::function<RigJson()> tunerState;      // {note,octave,cents,hz,active}
    std::function<RigJson()> metronomeState;   // {enabled,bpm,beatsPerBar,volume}
    std::function<void(const RigJson& data)> setMetronome; // {enabled,bpm,beatsPerBar,volume,tap}
    std::function<void()> tapMetronome;

    // Tuner controls (optional)
    std::function<void(const std::string& instrument)> setTunerInstrument;
    std::function<void(const std::string& presetId)> setTunerTuning;
    std::function<void(bool autoMode)> setTunerAuto;
    std::function<void(int stringIndex)> selectTunerString;
    std::function<RigJson()> telemetryState;   // {rttMs,jitterMs,packetLossPct,bitrateKbps,routeMode}
};

// Single command layer for Dear ImGui UI and the network bridge.
//
// Threading contract:
// - executeJson()/typed UI methods/pump() MUST run on the UI thread
//   (they touch Vst3Host, GR7NativeApi and UI-owned state).
// - submitAsync()/submitAndWait() are safe from any thread; the UI
//   thread drains the queue in pump() once per frame.
// - The phone-audio SPSC rings are the only cross-thread audio path:
//   network threads write phoneIn_/read phoneOut_, the audio callback
//   does the opposite. No mutexes/blocking anywhere in the callback.
class RigCommandBus {
public:
    RigCommandBus(Vst3Host* host, AudioEngine* engine) : host_(host), engine_(engine) {}

    RigCommandBus(const RigCommandBus&) = delete;
    RigCommandBus& operator=(const RigCommandBus&) = delete;

    // Executes one RG01 JSON payload {"type":"cmd","op":...,"data":{...}}
    // and returns the reply payload {"type":"rep","op":...,"data":{...}}.
    // UI thread only.
    std::string executeJson(const std::string& cmdJson, const RigBusHandlers& handlers);

    // Typed helpers used by UI widgets; they run the same executors as
    // the JSON commands above. UI thread only.
    bool presetLoad(const std::string& path, const RigBusHandlers& handlers);
    bool presetNext(const RigBusHandlers& handlers);
    bool presetPrev(const RigBusHandlers& handlers);
    bool presetShuffle(const RigBusHandlers& handlers);
    bool presetCapture(const RigBusHandlers& handlers);
    bool paramSet(std::uint32_t id, double normalized);

    // Any thread: queue a command for the next UI pump.
    void submitAsync(std::string cmdJson,
                     std::shared_ptr<std::promise<std::string>> reply);
    // Any thread: queue and block until the UI pump answers (or timeout).
    std::string submitAndWait(const std::string& cmdJson, int timeoutMs = 5000);
    // UI thread: execute all queued commands.
    void pump(const RigBusHandlers& handlers);
    std::size_t pendingCount() const {
        std::lock_guard<std::mutex> lock(queueMutex_);
        return queue_.size();
    }

    // Phone audio path (see SpscFloatRing contract).
    SpscFloatRing& phoneInRing() { return phoneIn_; }
    SpscFloatRing& phoneOutRing() { return phoneOut_; }
    void setPhoneAudioActive(bool on);
    bool phoneAudioActive() const { return phoneActive_.load(std::memory_order_relaxed); }

private:
    struct ExecResult {
        bool ok = false;
        RigJson value;
        std::string error;
        std::string code = "ERR";
    };

    ExecResult execPresetList(const RigBusHandlers& h);
    ExecResult execPresetLoad(const std::string& path, const RigBusHandlers& h);
    ExecResult execPresetStep(int dir, const RigBusHandlers& h);
    ExecResult execPresetShuffle(const RigBusHandlers& h);
    ExecResult execPresetCapture(const RigBusHandlers& h);
    ExecResult execParamList();
    ExecResult execParamGet(std::uint32_t id);
    ExecResult execParamSet(std::uint32_t id, double value);
    static ExecResult makeFail(std::string message, const char* code = "ERR");
    static ExecResult makeOk(RigJson value);
    ExecResult execEngineState(const RigBusHandlers& h);
    ExecResult execSetToggle(const RigJson& data, const RigBusHandlers& h);
    RigJson buildEngineState(const RigBusHandlers& h);
    static std::string makeReply(const std::string& op, const ExecResult& result);

    Vst3Host* host_ = nullptr;
    AudioEngine* engine_ = nullptr;

    SpscFloatRing phoneIn_;
    SpscFloatRing phoneOut_;
    std::atomic<bool> phoneActive_{false};

    struct Pending {
        std::string cmdJson;
        std::shared_ptr<std::promise<std::string>> reply;
    };
    mutable std::mutex queueMutex_;
    std::deque<Pending> queue_;
};
