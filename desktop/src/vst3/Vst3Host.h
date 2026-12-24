#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace Steinberg {
namespace Vst {
class IComponent;
class IAudioProcessor;
class IEditController;
}  // namespace Vst
class IPlugView;
}  // namespace Steinberg

struct ParamChange {
    std::uint32_t id;
    double value;
};

class SpscParamQueue {
public:
    static constexpr std::size_t kCapacity = 1024;
    bool push(std::uint32_t id, double value);
    bool pop(ParamChange& out);
    std::size_t size() const;

private:
    ParamChange buffer_[kCapacity];
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
};

struct ParamInfoView {
    std::uint32_t id;
    std::string title;
    double minValue;
    double maxValue;
};

struct ParamCacheEntry {
    std::uint32_t id = 0;
    std::string title;
    std::string shortTitle;
    std::string units;
    std::int32_t stepCount = 0;
    double defaultNormalized = 0.0;
    std::int32_t unitId = 0;
    std::int32_t flags = 0;
};

class Vst3Host {
public:
    Vst3Host();
    ~Vst3Host();

    bool load(const std::string& path, double sampleRate, std::uint32_t blockSize);
    bool setSampleRate(double sampleRate);
    bool loaded() const;
    void unload();

    std::uint32_t parameterCount() const;
    std::vector<ParamInfoView> parameters() const;
    bool setParameter(std::uint32_t id, double normalized);
    double getParameter(std::uint32_t id) const;

    bool loadPreset(const std::string& path);
    std::vector<std::string> scanPresets(const std::string& directory) const;

    // Diagnostics from the last loadPreset call.
    int lastSetStateResult() const;
    int lastPresetParamCount() const;
    bool lastSetStateOk() const;

    // Real-time audio path: zero allocations.
    void processBlock(const float* monoIn, float* outL, float* outR,
                      std::int32_t numSamples);
    void processBlockStereo(const float* inL, const float* inR, float* outL, float* outR,
                            std::int32_t numSamples);

    bool openEditor(void* parentWindow);
    bool resizeEditor(int width, int height);
    // Deferred editor resize handshake (UI thread only, never from resizeView).
    void requestEditorResize(int width, int height);
    void setEditorCropOffset(int x, int y);
    bool applyPendingEditorResize();
    // Current IPlugView size (native editor size after onSize); false if no view.
    bool editorViewSize(int& widthOut, int& heightOut) const;
    // Drain outputParameterChanges -> controller (UI thread, deduped).
    void applyOutputParams();
    const std::vector<ParamCacheEntry>& parameterCache() const;
    void refreshParameterCache();
    bool findParamByTitle(const std::string& title, std::uint32_t& outId) const;
    std::string paramValueString(std::uint32_t id) const;
    // VST3 session state (component state blob, not .ngrr). UI thread only.
    bool saveSessionState(const std::string& path);
    bool loadSessionState(const std::string& path);
    const std::string& loadedModulePath() const;
    bool sessionStateInfo(std::size_t& sizeOut, std::uint64_t& hashOut);
    // FNV hash + count over dynamic component params (IDs 17..256) from the cache.
    bool componentParamSignature(std::uint64_t& hashOut, std::size_t& countOut) const;
    std::string describeEditorWindows() const;
    // Post a synthetic WM_DROPFILES (or OLE drop when oleOnly) to the editor window.
    bool loadPresetViaDrop(const std::string& path, bool oleOnly = false);
    bool loadPresetViaOleDropAt(const std::string& path, int clientX, int clientY);
    int processBlockRET(const float* monoIn, float* outL, float* outR,
                        std::int32_t numSamples);
    int lastProcessResult() const;
    int processCalls() const;

private:
    struct Impl;
    Impl* impl_;
};
