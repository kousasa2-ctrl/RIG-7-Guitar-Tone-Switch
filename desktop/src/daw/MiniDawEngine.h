#pragma once
#include "daw/DawTypes.h"
#include <mutex>
#include <string>
#include <functional>

class SpscFloatRing;

class MiniDawEngine {
public:
    MiniDawEngine();
    ~MiniDawEngine();

    void setSampleRate(double sr);
    double sampleRate() const { return sampleRate_; }

    // Timeline editing (UI thread)
    void clear();
    uint32_t addAssetFromFile(const std::string& path, std::string& err);
    uint32_t addAssetFromSamples(const std::string& name, const std::vector<float>& interleavedStereo, uint32_t sr);
    uint32_t addClip(TrackRole track, uint32_t assetId, double timelineStartSec, double sourceOffsetSec = 0.0, double durationSec = -1.0);
    bool splitClip(uint32_t clipId, double timelineSplitSec);
    bool trimClip(uint32_t clipId, double newStartSec, double newEndSec); // timeline seconds
    bool deleteSelected();
    void selectClip(uint32_t clipId, bool selected);
    void clearSelection();
    void replaceBackingTrack(uint32_t assetId);
    uint32_t consolidateTrack(TrackRole track, std::string& err);

    std::vector<DawTrackState>& tracks() { return tracks_; }
    const std::vector<DawTrackState>& tracks() const { return tracks_; }
    const std::vector<AudioClip>& clips() const { return clips_; }
    const std::vector<std::shared_ptr<const AudioBufferAsset>>& assets() const { return assets_; }
    std::shared_ptr<const AudioBufferAsset> findAsset(uint32_t id) const;

    void publishSnapshot(); // UI thread: publish current state to audio thread
    std::shared_ptr<const TimelineSnapshot> snapshot() const { return std::atomic_load_explicit(&snapshot_, std::memory_order_acquire); }

    // Transport (UI thread sets atomics / state)
    void setPlaying(bool p);
    void setRecording(bool r);
    void setLoop(bool on, double aSec, double bSec);
    void setPosition(double sec);
    bool isPlaying() const { return playing_.load(); }
    bool isRecording() const { return recording_.load(); }
    double positionSec() const { return positionSec_.load(); }
    void advancePosition(double sec);

    void setRecSource(RecSource s) { recSource_.store((int)s); }
    RecSource recSource() const { return (RecSource)recSource_.load(); }

    // Recording buffers (allocated on UI thread)
    void beginRecordingCapture();
    // Drain capture ring into staging (UI thread). Returns frames drained.
    size_t drainRecording(float* dstInterleaved, size_t maxFrames);
    void finalizeRecording(const std::string& outDir, std::string& outPath, std::string& err);

    // Audio-thread safe: mix snapshot into interleaved stereo output (additive).
    static void MixSnapshot(const TimelineSnapshot& snap, double startSec, float* outInterleavedStereo, int frames, double sr, bool skipArmedTracks = false);

    // Access oscilloscope ring (audio pushes peaks)
    OscilloscopeRingBuffer& oscRing() { return oscRing_; }

    // Recording staging (UI thread)
    std::vector<float>& recStaging() { return recStaging_; }
    const std::vector<float>& recStaging() const { return recStaging_; }
    void clearRecStaging() { recStaging_.clear(); recStagingFrames_ = 0; }
    uint64_t recStagingFrames() const { return recStagingFrames_; }
    void appendRecStaging(const float* interleaved, size_t frames) { recStaging_.insert(recStaging_.end(), interleaved, interleaved+frames*2); recStagingFrames_ += frames; }

    // SPSC record ring (audio writes interleaved stereo, UI drains)
    class RecRing {
    public:
        void allocate(size_t frames);
        void clear();
        size_t write(const float* interleaved, size_t frames);
        size_t read(float* interleaved, size_t maxFrames);
        size_t availableRead() const;
    private:
        std::vector<float> buf_;
        std::atomic<size_t> head_{0}, tail_{0};
        size_t capFrames_ = 0;
    };
    RecRing& recRing() { return recRing_; }

private:
    static std::vector<std::pair<float,float>> computePeaks(const std::vector<float>& interleavedStereo, size_t framesPerPeak = 256);
    std::shared_ptr<const AudioBufferAsset> decodeFile(const std::string& path, std::string& err);

    double sampleRate_ = 48000.0;
    std::vector<DawTrackState> tracks_;
    std::vector<AudioClip> clips_;
    std::vector<std::shared_ptr<const AudioBufferAsset>> assets_;
    uint32_t nextAssetId_ = 1;
    uint32_t nextClipId_ = 1;

    std::shared_ptr<const TimelineSnapshot> snapshot_;

    std::atomic<bool> playing_{false};
    std::atomic<bool> recording_{false};
    std::atomic<double> positionSec_{0.0};
    std::atomic<bool> loopOn_{false};
    std::atomic<double> loopA_{0.0};
    std::atomic<double> loopB_{8.0};
    std::atomic<int> recSource_{(int)RecSource::GuitarWet};

    OscilloscopeRingBuffer oscRing_;
    RecRing recRing_;
    std::vector<float> recStaging_;
    uint64_t recStagingFrames_ = 0;
};
