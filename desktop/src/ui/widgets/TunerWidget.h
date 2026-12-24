#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
struct WidgetState;
class AudioEngine;

struct TunerStringView {
    std::string name;
    double targetHz = 0.0;
    int midiNote = 0;
};

struct TunerWidgetState {
    float smoothHz = 0.0f;
    float smoothCents = 0.0f;
    bool hasSignal = false;
    float conf = 0.0f;
    int noteIndex = -1;
    int octave = 0;
    float hz = 0.0f;
    // Stability: median of last 5 Hz + note hysteresis (+/-15 cents)
    float histHz[5] = {};
    int histCount = 0;
    int histPos = 0;
    int stableMidi = -999;

    // New TunerCore-backed fields (UI thread only)
    bool enabled = false;
    bool locked = false;
    bool autoMode = true;
    double targetHz = 0.0;
    double rmsDb = -100.0;
    int activeStringIndex = -1;
    std::string noteName;
    std::string instrumentId = "electric";
    std::string presetId = "guitar_standard";
    std::vector<TunerStringView> strings;
    static constexpr std::size_t kHistory = 128;
    std::array<float, kHistory> centsHistory{};
    std::array<std::uint8_t, kHistory> validHistory{};
    std::size_t historyPos = 0;

    // Control callbacks (set by MainWindow; may be empty)
    std::function<void(const std::string& instrument)> onInstrument;
    std::function<void(const std::string& presetId)> onPreset;
    std::function<void(bool autoMode)> onAutoMode;
    std::function<void(int stringIndex)> onSelectString;
};

void RenderTunerWidget(WidgetState& w, float width, AudioEngine* engine, TunerWidgetState& st);
