#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <atomic>
#include <array>

enum class TrackRole : uint8_t { Backing = 0, Vocal = 1, Guitar = 2 };
enum class RecSource : uint8_t { GuitarDI = 0, GuitarWet = 1, VocalMic = 2, FullMix = 3 };

struct AudioBufferAsset {
    uint32_t id = 0;
    std::string filePath;
    std::vector<float> interleavedSamples; // stereo float32
    std::vector<std::pair<float,float>> waveformPeaks; // per 256 frames (min,max) of mono mix
    double durationSec = 0.0;
    uint32_t sampleRate = 48000;
};

struct AudioClip {
    uint32_t clipId = 0;
    TrackRole track = TrackRole::Backing;
    uint32_t assetId = 0;
    double timelineStartSec = 0.0;
    double sourceOffsetSec = 0.0;
    double durationSec = 0.0;
    float gainDb = 0.0f;
    float fadeInSec = 0.0f;
    float fadeOutSec = 0.0f;
    bool selected = false;
};

struct DawTrackState {
    TrackRole role = TrackRole::Backing;
    std::string title;
    float volume = 1.0f;
    float pan = 0.0f; // -1..1
    bool mute = false;
    bool solo = false;
    bool armed = false;
};

struct TimelineSnapshot {
    std::vector<DawTrackState> tracks;
    std::vector<AudioClip> clips;
    std::vector<std::shared_ptr<const AudioBufferAsset>> assets;
    double sampleRate = 48000.0;
};

struct PeakMinMax { float minv = 0.0f; float maxv = 0.0f; };

// Lock-free SPSC ring for oscilloscope peaks (audio callback pushes, UI pops).
class OscilloscopeRingBuffer {
public:
    static constexpr uint32_t kCap = 1024; // power of two
    bool push(PeakMinMax v) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        const uint32_t next = (head + 1u) & (kCap - 1u);
        if (next == tail_.load(std::memory_order_acquire)) return false;
        buf_[head] = v;
        head_.store(next, std::memory_order_release);
        return true;
    }
    bool pop(PeakMinMax& out) {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        out = buf_[tail];
        tail_.store((tail + 1u) & (kCap - 1u), std::memory_order_release);
        return true;
    }
    void clear() { tail_.store(head_.load(std::memory_order_relaxed), std::memory_order_release); }
private:
    std::array<PeakMinMax, kCap> buf_{};
    std::atomic<uint32_t> head_{0};
    std::atomic<uint32_t> tail_{0};
};
