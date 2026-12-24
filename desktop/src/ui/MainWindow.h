#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <atomic>
#include <vector>
#include <cstdint>
#include "audio/AudioEngine.h"
#include "presets/PresetCatalog.h"
#include "ui/WidgetManager.h"
#include "ui/widgets/AudioVisualizerWidget.h"
#include "ui/widgets/SystemMonitorWidget.h"
#include "ui/widgets/TunerWidget.h"
#include "tuner/TunerCore.h"
#include "ui/widgets/FretboardWidget.h"
#include "ui/widgets/MetronomeWidget.h"
#include "daw/RecorderDawWidget.h"

class AudioEngine;
class RigCommandBus;
class RigNetBridge;
#include "net/RigBtBridge.h"
class Vst3Host;

class MainWindow {
public:
    bool create(Vst3Host& host, AudioEngine& engine,
                const std::vector<std::string>& presets);
    void run();
    ~MainWindow();

    bool smoke = false;  // auto-close after ~2 s for UI smoke tests
    bool smokeOpenAmps_ = false; // debug/screenshot: open Amplifiers section
    bool smokeFretboardTeacher_ = false; // debug/screenshot: open fretboard in Teacher mode
    bool smokeFretboardMonitor_ = false; // debug/screenshot: force fretboard monitor mode
    AudioMode initialMode = AudioMode::Vst3Process;
    std::string presetsDir_; // scanned .ngrr directory (can be overridden via UI/host_state)

private:
    Vst3Host* host_ = nullptr;
    AudioEngine* engine_ = nullptr;
    std::unique_ptr<RigCommandBus> bus_;
    std::unique_ptr<RigNetBridge> net_;
    std::unique_ptr<RigBtBridge> bt_;
    std::vector<std::string> presets_;
    std::vector<std::string> filtered_;
    PresetCatalog catalog_;
    PresetFilters filters_;
    PresetSort sort_ = PresetSort::AlphabeticalAsc;
    char search_[256]{};
    void* hwnd_ = nullptr;
    void* pluginHwnd_ = nullptr;

    // Modern layout state (see ModernTheme / ApplyModernTheme in MainWindow.cpp).
    bool componentsTab_ = false;
    std::string currentPresetName_;
    std::string currentPresetPath_;
    std::string abA_;
    std::string abB_;
    int abSlot_ = 0;
    bool tunerOn_ = false;
    bool metroOn_ = false;
    bool looperOn_ = false;
    bool gateOn_ = false;
    bool limiterOn_ = false;
    bool lrRight_ = false;
    bool presetSaved_ = false;
    float masterVol_ = -1.0f;
    float uiScale_ = 1.0f;
    float inPeakHold_ = 0.0f;
    float outPeakHold_ = 0.0f;
    double inPeakHoldTime_ = 0.0;
    double outPeakHoldTime_ = 0.0;
    bool browserVisible_ = true;
    InputConfig inputConfig_ = InputConfig::Stereo;
    float inputLevelDb_ = 0.0f;
    float outputLevelDb_ = 0.0f;
    float gateThresholdDb_ = -70.0f;
    bool audioEngineOn_ = true;
    bool presetModified_ = false;
    bool userContentOnly_ = false;
    int favFilter_ = -1;
    std::map<std::string, int> favorites_;
    std::vector<std::string> recentPresets_;
    int presetQuickMode_ = 0; // 0=All,1=Favorites,2=Mine,3=Recent
    int presetListSelected_ = -1;
    bool showSaveAs_ = false;
    bool showAbout_ = false;
    bool showAudioSettings_ = false;
    char saveAsName_[128]{};
    std::string infoText_ = "Наведите или кликните узел цепи для деталей.";
    char quickParamSearch_[128]{};
    // 8 macro slots: bound parameter id (0 = unbound) and cached label.
    std::uint32_t macroParamIds_[8]{};
    char macroLabels_[8][64]{};
    float macroBpm_ = 120.0f;
    float macroMetroVol_ = 0.35f;

    WidgetManager widgets_;
    VizState vizState_;
    SysMonState sysMonState_;
    TunerWidgetState tunerState_;
    rig::tuner::TunerCore tunerCore_;
    std::atomic<bool> tunerThreadStop_{false};
    std::thread tunerThread_;
    FretboardState fretboardState_;
    MetronomeWidgetState metronomeState_;
    RecorderDawState recorderDawState_;
    unsigned int currentSampleRate_ = 48000;
    unsigned int currentBufferSize_ = 256;
    bool tapedeckPreOn_ = false;
    bool tapedeckPreLoop_ = true;
    bool tapedeckPostOn_ = false;
    float tapedeckPreGain_ = 1.0f;
    std::string tapedeckPrePath_;
    std::string tapedeckPreError_;
    std::string tapedeckPostPath_;
    bool tapedeckPreNeedLoad_ = false;
    std::string tapedeckPreLoadedName_;
    std::vector<float> tapedeckPostBuf_;
    std::string tapedeckPostStatus_;
    std::string compCategory_ = "Amplifiers";
    std::set<std::string> pinnedComps_;
    bool showCompPresets_ = false;
    bool showRightWidgets_ = true;
    bool paramsTab_ = false;
    char paramSearch_[128]{};
    bool paramCanAutomateOnly_ = false;
    bool paramModifiedOnly_ = false;
    char bindTitle_[128]{};
    std::string bindResult_;
    std::vector<std::string> paramBindings_;
    bool niFull_ = false; // default: rack-only crop mode
    bool startupPresetApplied_ = false;
    bool presetLoaded_ = false;
    bool autoRack_ = true;
    int autoPollFrames_ = 0;
    int autoRackCountdown_ = 0;
    bool scrollParamsToTop_ = false;
    bool autoBaselineInit_ = false;
    std::uint64_t lastAutoSig_ = 0;
    std::size_t lastAutoCount_ = 0;
    std::size_t lastAutoSize_ = 0;
    std::uint64_t lastAutoHash_ = 0;
    bool autoPending_ = false;
    std::uint64_t autoPendingSig_ = 0;
    std::size_t autoPendingSize_ = 0;
    std::uint64_t autoPendingHash_ = 0;
    int autoPendingStable_ = 0;
    int autoPendingAge_ = 0;
    std::uint64_t dropBeforeSig_ = 0;
    std::size_t dropBeforeCount_ = 0;
    std::string presetStatus_;
    int pendingDropFrames_ = 0;
    std::size_t dropBeforeSize_ = 0;
    std::uint64_t dropBeforeHash_ = 0;
    void saveHostState();
    void loadHostState();
};

