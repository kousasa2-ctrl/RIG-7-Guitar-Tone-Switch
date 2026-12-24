#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

struct DeviceInfo {
    std::string name;
    unsigned int inputChannels;
    unsigned int outputChannels;
    unsigned int sampleRate;
};

enum class AudioMode { TestTone, Passthrough, Vst3Process };
enum class InputConfig { LeftMono, Stereo, RightMono };

// Safety ceiling for device output: hot presets (e.g. "12 Bit Blues") render
// peaks well above 0 dBFS; never hand NaN/inf or over-range samples to the DAC.
inline float clampOutputSample(float v) {
    if (std::isnan(v)) return 0.0f;
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

class SpscFloatRing;
class Vst3Host;
class MiniDawEngine;

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    bool initialize();
    std::vector<DeviceInfo> enumerateDevices() const;
    bool selectDevice(const std::string& name);
    bool selectInputDevice(const std::string& name);
    void clearInputDevice();
    void setTestSignalInVst3(bool enabled);
    bool testSignalInVst3() const;
    unsigned long long captureFrames() const;
    void setVst3Host(Vst3Host* host);
    // Phone audio path (RigCommandBus rings): when active, the callback
    // pulls interleaved stereo float input from the ring instead of the
    // device and pushes processed output into the return ring.
    // Pointer must be stable for the engine lifetime (set once).
    void setPhoneAudioRings(SpscFloatRing* inRing, SpscFloatRing* outRing);
    void setPhoneAudioActive(bool on);
    bool phoneAudioActive() const;
    void setLimiterEnabled(bool enabled);
    bool limiterEnabled() const;
    void setInputConfig(InputConfig config);
    InputConfig inputConfig() const;
    void setInputGainDb(float db);
    float inputGainDb() const;
    void setOutputGainDb(float db);
    float outputGainDb() const;
    void setGateEnabled(bool enabled);
    bool gateEnabled() const;
    void setGateThresholdDb(float db);
    float gateThresholdDb() const;
    bool start(AudioMode mode, unsigned int sampleRate, unsigned int bufferSize);
    void stop();
    bool isRunning() const;
    std::atomic<float>& inputLevelDb() { return inputLevelDb_; }
    std::atomic<float>& outputLevelDb() { return outputLevelDb_; }
    std::atomic<float>& inputPeak() { return inputPeak_; }
    std::atomic<float>& outputPeak() { return outputPeak_; }
    std::atomic<float>& loadPercent() { return loadPercent_; }
    // Zero-crossing pitch estimate (Hz) updated in the VST3 callback;
    // 0 when no periodic input signal is detected.
    std::atomic<float>& tunerFreq() { return tunerFreq_; }
    std::atomic<bool>& gateActive() { return gateActive_; }
    // Tapedeck Pre: independent dry-track player (before effects).
    // Loads via miniaudio decoder (WAV/MP3/FLAC), resampled to engine rate.
    bool loadTapedeckPreFile(const std::wstring& path);
    std::string tapedeckPreError() const;
    void setTapedeckPrePlaying(bool on);
    bool tapedeckPrePlaying() const;
    void setTapedeckPreLoop(bool on);
    bool tapedeckPreLoop() const;
    void setTapedeckPreGain(float gain);
    void seekTapedeckPreSeconds(double seconds);
    double tapedeckPrePositionSeconds() const;
    double tapedeckPreDurationSeconds() const;
    std::wstring tapedeckPrePath() const;

    // Tapedeck Post: capture processed stereo output; UI drains via takeTapedeckPost().
    void setTapedeckPostEnabled(bool on);
    bool tapedeckPostEnabled() const;
    std::vector<float> takeTapedeckPost();
    double tapedeckPostCapturedSeconds() const;
    // Metronome click mixed into output.
    void setMetronomeEnabled(bool on);
    bool metronomeEnabled() const;
    void setMetronomeBpm(float bpm);
    void setMetronomeVolume(float vol);
    void metronomeTapTempo();

    // Visualizer / tuner tap rings (lock-free, callback writes mono samples).
    // source: 0 = input (DI, pre-gate), 1 = output (post-FX)
    void setVisualizerTapEnabled(bool on, int source);
    // Drain up to maxSamples mono floats from the selected visualizer source.
    // Returns number of samples written.
    std::size_t drainVisualizerMono(float* dst, std::size_t maxSamples);
    // Drain mono input samples for tuner (always DI/input tap).
    std::size_t drainTunerMono(float* dst, std::size_t maxSamples);
    double sampleRate() const;

    // Virtual guitar (lock-free command queue). Mixed into VST3 input (DI).
    void virtualGuitarNoteOn(int stringIdx, int fret, int midiPitch, float velocity);
    void virtualGuitarNoteOff(int stringIdx);
    void virtualGuitarAllOff();
    void setVirtualGuitarEnabled(bool on);
    void setVirtualGuitarGain(float g);

    // Mini-DAW integration (non-owning)
    void setDawEngine(MiniDawEngine* daw);

    AudioMode mode() const;

    static constexpr double kToneFrequency = 440.0;
    static constexpr float kToneAmplitude = 0.251188643f; // -12 dBFS

private:
    struct Impl;
    Impl* impl_;
    std::atomic<float> inputLevelDb_{-80.0f};
    std::atomic<float> outputLevelDb_{-80.0f};
    std::atomic<float> inputPeak_{0.0f};
    std::atomic<float> outputPeak_{0.0f};
    std::atomic<float> loadPercent_{0.0f};
    std::atomic<float> tunerFreq_{0.0f};
    std::atomic<bool> gateActive_{false};
};
