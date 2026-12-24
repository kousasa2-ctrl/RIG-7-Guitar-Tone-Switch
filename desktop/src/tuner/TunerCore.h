#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace rig::tuner {

enum class InstrumentType {
    Chromatic = 0,
    ElectricGuitar,
    AcousticGuitar,
    Bass4,
    Bass5,
    Ukulele,
    Custom
};

struct StringDef {
    std::string name;
    double targetHz = 0.0;
    int midiNote = 0;
};

struct TuningPreset {
    std::string id;
    std::string name;
    std::vector<StringDef> strings; // low to high (index 0 = lowest)
};

struct TunerSnapshot {
    bool enabled = false;
    bool signalDetected = false;
    bool locked = false;
    bool autoMode = true;
    double detectedHz = 0.0;
    double targetHz = 0.0;
    double cents = 0.0;
    double confidence = 0.0;
    double rmsDb = -100.0;
    int midiNote = -1;
    std::string noteName;
    int activeStringIndex = -1; // -1 chromatic/none
    std::vector<StringDef> strings;
    static constexpr std::size_t kHistory = 128;
    std::array<float, kHistory> centsHistory{};
    std::array<std::uint8_t, kHistory> validHistory{};
    std::size_t historyPos = 0; // next write
};

class TunerCore {
public:
    TunerCore();

    // RT-safe: may be called from audio thread. Copies into lock-free ring buffer.
    void pushAudioBlock(const float* samples, std::size_t numFrames, double sampleRate) noexcept;

    // Call from UI/worker thread. Drains ring and updates snapshot.
    void processPending();

    void setEnabled(bool on);
    void setInstrument(InstrumentType t);
    void setTuningPreset(const std::string& presetId);
    void setAutoMode(bool autoMode);
    void selectManualString(int stringIndex);
    void setReferenceA4(double a4Hz);

    TunerSnapshot snapshot() const;
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
    std::vector<TuningPreset> presetsFor(InstrumentType t) const;
    InstrumentType instrument() const { return static_cast<InstrumentType>(instrument_.load()); }

private:
    struct Ring {
        static constexpr std::size_t kSize = 16384; // power of two
        std::array<float, kSize> buf{};
        std::atomic<std::size_t> write{0};
        std::atomic<std::size_t> read{0};
        void push(const float* s, std::size_t n) noexcept;
        std::size_t pop(float* dst, std::size_t maxN) noexcept;
        std::size_t available() const noexcept;
    };

    static double midiToHz(double midi, double a4);
    static int hzToMidi(double hz, double a4);
    static std::string midiToNoteName(int midi);
    static double centsBetween(double hz, double targetHz);

    void ensurePreset();
    void updateTarget(double hz);
    double detectPitchYin(const float* x, std::size_t n, double sr, double minHz, double maxHz, double& confOut) const;
    void pushHistory(float cents, bool valid);

    mutable Ring ring_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> autoMode_{true};
    std::atomic<int> manualString_{-1};
    std::atomic<int> instrument_{static_cast<int>(InstrumentType::ElectricGuitar)};
    std::atomic<double> a4_{440.0};

    // UI-thread state
    std::atomic<double> sampleRate_{48000.0};
    std::vector<float> analysisBuf_;
    std::vector<float> work_;
    TunerSnapshot snap_;
    std::string presetId_;
    double smoothHz_ = 0.0;
    double smoothCents_ = 0.0;
    int stableString_ = -1;
    int stableCount_ = 0;
    int lastMidi_ = -999;
    int octaveRejectCount_ = 0;
    double lastGoodHz_ = 0.0;
    // median history (per-instance)
    double hzHistBuf_[5] = {0,0,0,0,0};
    int hzHistCount_ = 0;
    int hzHistPos_ = 0;

    // HPF state
    double hpfX1_ = 0.0, hpfX2_ = 0.0, hpfY1_ = 0.0, hpfY2_ = 0.0;

    mutable std::mutex mu_;
};

} // namespace rig::tuner


