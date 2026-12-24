#pragma once
#include <atomic>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <vector>
#include <array>

struct GuitarCmd {
    enum Type : uint8_t { None=0, NoteOn=1, NoteOff=2, AllOff=3 };
    Type type = None;
    int stringIdx = 0;
    int fret = 0;
    int midiPitch = 64;
    float velocity = 0.8f;
};

class VirtualGuitarEngine {
public:
    static constexpr int kMaxVoices = 16;
    static constexpr int kCmdCap = 256;

    VirtualGuitarEngine();

    // UI thread: enqueue (lock-free). Drops if full.
    bool pushCommand(const GuitarCmd& c);

    // Audio callback: consume commands and render into stereo buffers (additive).
    void renderAdd(float* outL, float* outR, int n, double sampleRate);

    void setEnabled(bool on) { enabled_.store(on, std::memory_order_relaxed); }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
    void setGain(float g) { gain_.store(g, std::memory_order_relaxed); }

    // For tests / diagnostics
    int activeVoiceCount() const;

private:
    struct Voice {
        bool active = false;
        int stringIdx = -1;
        int midiPitch = -1;
        double phase = 0.0;
        double phaseInc = 0.0;
        float env = 0.0f;
        float decay = 0.9995f;
        float filterMem = 0.0f;
        // simple Karplus-Strong delay line
        std::array<float, 2048> delay{};
        int delayLen = 100;
        int delayPos = 0;
        float ksDamp = 0.5f;
        float pluckGain = 0.0f;
    };

    void handleCmd(const GuitarCmd& c, double sampleRate);
    void noteOn(int stringIdx, int midiPitch, float velocity, double sampleRate);
    void noteOff(int stringIdx);

    Voice voices_[kMaxVoices];
    std::array<GuitarCmd, kCmdCap> q_{};
    std::atomic<uint32_t> qHead_{0};
    std::atomic<uint32_t> qTail_{0};
    std::atomic<bool> enabled_{true};
    std::atomic<float> gain_{0.7f};
    uint32_t noiseState_ = 2463534242u;
};
