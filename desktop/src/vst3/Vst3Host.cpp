#include "AppPaths.h"
#include "vst3/Vst3Host.h"
#include "vst3/OleDrop.h"

#include <windows.h>
#include <objidl.h>
#include <ole2.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "presets/NgrrLoader.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

class HostHandler : public U::Implements<U::Directly<IComponentHandler>> {
public:
    tresult PLUGIN_API beginEdit(ParamID id) override { lastId_ = id; return kResultTrue; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override {
        queue_.push(id, value);
        controller_->setParamNormalized(id, value);
        return kResultTrue;
    }
    tresult PLUGIN_API endEdit(ParamID id) override { lastId_ = id; return kResultTrue; }
    tresult PLUGIN_API restartComponent(int32 flags) override {
        lastFlags_ = flags;
        if (dirtyFlag_) dirtyFlag_->store(true, std::memory_order_relaxed);
        return kResultTrue;
    }
    SpscParamQueue queue_;
    IEditController* controller_ = nullptr;
    std::atomic<bool>* dirtyFlag_ = nullptr;
    ParamID lastId_ = 0;
    int32 lastFlags_ = 0;
};

class HostFrame : public IPlugFrame {
public:
    void* parent = nullptr;
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (!obj) return kResultFalse;
        if (std::memcmp(iid, IPlugFrame::iid, sizeof(TUID)) == 0) {
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kResultFalse;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    // Deferred handshake: never move windows or call onSize from inside
    // resizeView (re-entering the NI editor hangs). Just record the request;
    // Vst3Host::applyPendingEditorResize() applies it on the UI thread.
    std::atomic<int> pendingW{0};
    std::atomic<int> pendingH{0};
    std::atomic<bool> hasPending{false};
    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override {
        (void)view;
        if (!newSize) return kResultFalse;
        const int w = newSize->right - newSize->left;
        const int h = newSize->bottom - newSize->top;
        if (w <= 0 || h <= 0) return kResultFalse;
        pendingW.store(w, std::memory_order_relaxed);
        pendingH.store(h, std::memory_order_relaxed);
        hasPending.store(true, std::memory_order_relaxed);
        return kResultTrue;
    }
};

class RawStream : public U::Implements<U::Directly<IBStream>> {
public:
    const char* data = nullptr;
    TSize size = 0;
    TSize pos = 0;
    tresult PLUGIN_API read(void* buffer, int32 numBytes, int32* readBytes) override {
        if (!buffer || !data) return kResultFalse;
        const TSize available = size > pos ? size - pos : 0;
        const TSize n = (std::min)(static_cast<TSize>(numBytes), available);
        if (n > 0) std::memcpy(buffer, data + pos, static_cast<std::size_t>(n));
        pos += n;
        if (readBytes) *readBytes = static_cast<int32>(n);
        return kResultTrue;
    }
    tresult PLUGIN_API write(void*, int32 numBytes, int32* written) override {
        if (written) *written = numBytes;
        return kResultTrue;
    }
    tresult PLUGIN_API seek(int64 offset, int32 mode, int64* result) override {
        int64 base = mode == 0 ? 0 : (mode == 1 ? pos : size);
        int64 np = base + offset;
        if (np < 0) np = 0;
        if (np > static_cast<int64>(size)) np = size;
        pos = static_cast<TSize>(np);
        if (result) *result = np;
        return kResultTrue;
    }
    tresult PLUGIN_API tell(int64* result) override {
        if (result) *result = pos;
        return kResultTrue;
    }
};

class PreallocParamChanges : public U::Implements<U::Directly<IParameterChanges>> {
public:
    struct Point { ParamID id; ParamValue value; };
    Point points_[SpscParamQueue::kCapacity];
    int32 count_ = 0;

    void clear() { count_ = 0; }
    bool add(ParamID id, ParamValue value) {
        if (count_ >= static_cast<int32>(SpscParamQueue::kCapacity)) return false;
        points_[count_++] = {id, value};
        return true;
    }
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
        if (count_ >= static_cast<int32>(SpscParamQueue::kCapacity)) return nullptr;
        index = count_++;
        points_[index] = Point{id, 0.0};
        return &queues_[index];
    }
    int32 PLUGIN_API getParameterCount() override { return count_; }
    IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
        if (index < 0 || index >= count_) return nullptr;
        queues_[index].id = points_[index].id;
        queues_[index].value = points_[index].value;
        queues_[index].pointCount = 1;
        return &queues_[index];
    }
private:
    class OnePoint : public U::Implements<U::Directly<IParamValueQueue>> {
    public:
        ParamID id = 0;
        ParamValue value = 0.0;
        int32 pointCount = 0;
        ParamID PLUGIN_API getParameterId() override { return id; }
        int32 PLUGIN_API getPointCount() override { return pointCount; }
        tresult PLUGIN_API getPoint(int32 index, int32& offset, ParamValue& valueOut) override {
            if (index != 0) return kResultFalse;
            offset = 0;
            valueOut = value;
            return kResultTrue;
        }
        tresult PLUGIN_API addPoint(int32 offset, ParamValue v, int32& index) override {
            index = 0;
            value = v;
            pointCount = 1;
            return kResultTrue;
        }
    };
    OnePoint queues_[SpscParamQueue::kCapacity];
};

// Sink for ProcessData::outputParameterChanges (plugin -> host values).
// The audio thread drains entries into a lock-free SPSC queue after process().
class OutputParamSink : public U::Implements<U::Directly<IParameterChanges>> {
public:
    struct Entry { ParamID id = 0; ParamValue value = 0.0; int32 points = 0; };
    static constexpr int32 kMaxEntries = 64;
    Entry entries[kMaxEntries]{};
    int32 count_ = 0;

    void clear() { count_ = 0; }

    class Queue : public U::Implements<U::Directly<IParamValueQueue>> {
    public:
        OutputParamSink* sink = nullptr;
        int32 index = -1;
        ParamID PLUGIN_API getParameterId() override {
            return (sink && index >= 0) ? sink->entries[index].id : 0;
        }
        int32 PLUGIN_API getPointCount() override {
            return (sink && index >= 0) ? sink->entries[index].points : 0;
        }
        tresult PLUGIN_API getPoint(int32 i, int32& offset, ParamValue& valueOut) override {
            if (!sink || index < 0 || i != 0) return kResultFalse;
            offset = 0;
            valueOut = sink->entries[index].value;
            return kResultTrue;
        }
        tresult PLUGIN_API addPoint(int32 offset, ParamValue value, int32& indexOut) override {
            (void)offset;
            if (!sink || index < 0) return kResultFalse;
            sink->entries[index].value = value;
            ++sink->entries[index].points;
            indexOut = 0;
            return kResultTrue;
        }
    };

    IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
        if (count_ >= kMaxEntries) {
            index = 0;
            return &queues_[0];
        }
        index = count_++;
        entries[index] = Entry{id, 0.0, 0};
        queues_[index].sink = this;
        queues_[index].index = index;
        return &queues_[index];
    }
    int32 PLUGIN_API getParameterCount() override { return count_; }
    IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
        if (index < 0 || index >= count_) return nullptr;
        return &queues_[index];
    }

private:
    Queue queues_[kMaxEntries];
};

}  // namespace

struct Vst3Host::Impl {
    std::shared_ptr<VST3::Hosting::Module> module;
    std::unique_ptr<PlugProvider> provider;
    IPtr<IComponent> component;
    IPtr<IAudioProcessor> processor;
    IPtr<IEditController> controller;
    IPlugView* view = nullptr;
    IPtr<IEditControllerHostEditing> hostEditing;
    HostHandler handler;
    OutputParamSink outputSink;
    SpscParamQueue outQueue_;
    std::vector<ParamCacheEntry> paramCache_;
    std::map<std::uint32_t, double> lastParamValues_;
    std::atomic<bool> paramStructureDirty{false};
    int lastEditorW = 0;
    int lastEditorH = 0;
    bool applyingResize = false;
    int cropX = 0;
    int cropY = 0;
    HostFrame frame;
    PreallocParamChanges paramChanges;
    ProcessData processData{};
    AudioBusBuffers inputBus[2]{};
    AudioBusBuffers outputBus[1]{};
    float* inChannels[2]{};
    float* outChannels[2]{};
    float silence[512]{};
    float silence2[512]{};
    float* silenceBufs[2]{};
    float inBufL[512]{};
    float inBufR[512]{};
    bool loaded = false;
    double sampleRate = 48000.0;
    std::string modulePath;
    tresult lastProcessResult = kResultFalse;
    int processCalls = 0;
    tresult lastSetStateResult = kResultFalse;
    int lastPresetParamCount = 0;

    void prepareParamChanges() {
        paramChanges.clear();
        ParamChange pc;
        while (handler.queue_.pop(pc)) {
            int32 idx = paramChanges.getParameterCount();
            if (idx >= SpscParamQueue::kCapacity) break;
            paramChanges.points_[idx] = PreallocParamChanges::Point{pc.id, pc.value};
            ++paramChanges.count_;
        }
    }

    void prepareProcess(float* inL, float* inR, float* outL, float* outR, int32 frames) {
        inChannels[0] = inL;
        inChannels[1] = inR;
        outChannels[0] = outL;
        outChannels[1] = outR;
        inputBus[0].numChannels = 2;
        inputBus[0].channelBuffers32 = inChannels;
        inputBus[0].silenceFlags = 0;
        inputBus[1].numChannels = 2;
        inputBus[1].channelBuffers32 = silenceBuffers();
        inputBus[1].silenceFlags = 3;  // both sidechain channels are silent
        outputBus[0].numChannels = 2;
        outputBus[0].channelBuffers32 = outChannels;
        outputBus[0].silenceFlags = 0;
        processData.processMode = kRealtime;
        processData.symbolicSampleSize = kSample32;
        processData.numSamples = frames;
        processData.numInputs = 2;
        processData.numOutputs = 1;
        processData.inputs = inputBus;
        processData.outputs = outputBus;
        prepareParamChanges();
        processData.inputParameterChanges = &paramChanges;
        outputSink.clear();
        processData.outputParameterChanges = &outputSink;
    }

    float** silenceBuffers() {
        silenceBufs[0] = silence;
        silenceBufs[1] = silence2;
        return silenceBufs;
    }
};

bool SpscParamQueue::push(std::uint32_t id, double value) {
    const auto next = (tail_.load(std::memory_order_relaxed) + 1) % kCapacity;
    if (next == head_.load(std::memory_order_acquire)) return false;
    buffer_[tail_.load(std::memory_order_relaxed)] = ParamChange{id, value};
    tail_.store(next, std::memory_order_release);
    return true;
}

bool SpscParamQueue::pop(ParamChange& out) {
    const auto h = head_.load(std::memory_order_relaxed);
    if (h == tail_.load(std::memory_order_acquire)) return false;
    out = buffer_[h];
    head_.store((h + 1) % kCapacity, std::memory_order_release);
    return true;
}

std::size_t SpscParamQueue::size() const {
    return (tail_.load(std::memory_order_acquire) -
            head_.load(std::memory_order_acquire) + kCapacity) % kCapacity;
}

Vst3Host::Vst3Host() : impl_(new Impl()) {}
Vst3Host::~Vst3Host() { unload(); delete impl_; }

bool Vst3Host::loaded() const { return impl_->loaded; }

const std::string& Vst3Host::loadedModulePath() const { return impl_->modulePath; }

bool Vst3Host::load(const std::string& path, double sampleRate, std::uint32_t blockSize) {
    std::filesystem::path p(path);
    if (p.has_extension() && p.extension() != ".vst3") return false;
    if (!p.has_extension()) {
        p = p / "Contents" / "x86_64-win" / (p.filename().string() + ".vst3");
    }
    if (!std::filesystem::exists(p)) return false;
    impl_->modulePath = p.string();

    std::string error;
    auto module = VST3::Hosting::Module::create(p.string(), error);
    if (!module) return false;
    auto factory = module->getFactory();
    auto classes = factory.classInfos();
    const VST3::Hosting::ClassInfo* chosen = nullptr;
    for (const auto& c : classes) {
        if (c.category() == kVstAudioEffectClass) { chosen = &c; break; }
    }
    if (!chosen) return false;

    impl_->module = std::move(module);
    // Direct factory creation, mirroring legacy_python/vst3_native.py (no PlugProvider).
    auto* ifactory = impl_->module->getFactory().get().get();
    if (!ifactory) return false;

    void* componentPtr = nullptr;
    if (ifactory->createInstance(chosen->ID().data(), IComponent::iid,
                                 &componentPtr) != kResultTrue || !componentPtr) {
        return false;
    }
    impl_->component = static_cast<IComponent*>(componentPtr);
    if (impl_->component->initialize(nullptr) != kResultTrue) return false;

    void* procPtr = nullptr;
    impl_->component->queryInterface(IAudioProcessor::iid, &procPtr);
    impl_->processor = static_cast<IAudioProcessor*>(procPtr);
    if (!impl_->processor) return false;

    void* ctrlPtr = nullptr;
    if (impl_->component->queryInterface(IEditController::iid, &ctrlPtr) == kResultTrue &&
        ctrlPtr) {
        impl_->controller = static_cast<IEditController*>(ctrlPtr);
    } else {
        Steinberg::TUID ctrlCid{};
        if (impl_->component->getControllerClassId(ctrlCid) == kResultTrue) {
            void* created = nullptr;
            if (ifactory->createInstance(ctrlCid, IEditController::iid, &created) == kResultTrue &&
                created) {
                impl_->controller = static_cast<IEditController*>(created);
                impl_->controller->initialize(nullptr);
            }
        }
    }
    if (impl_->controller) {
        impl_->handler.controller_ = impl_->controller;
        impl_->handler.dirtyFlag_ = &impl_->paramStructureDirty;
        impl_->controller->setComponentHandler(&impl_->handler);
        void* hePtr = nullptr;
        if (impl_->controller->queryInterface(IEditControllerHostEditing::iid, &hePtr) == kResultTrue &&
            hePtr) {
            impl_->hostEditing = static_cast<IEditControllerHostEditing*>(hePtr);
        }
        // NI ships separate component/controller objects; connect both
        // directions per Steinberg IConnectionPoint contract.
        void *cpComp = nullptr, *cpCtrl = nullptr;
        if (impl_->component->queryInterface(IConnectionPoint::iid, &cpComp) == kResultTrue &&
            impl_->controller->queryInterface(IConnectionPoint::iid, &cpCtrl) == kResultTrue &&
            cpComp && cpCtrl) {
            auto* a = static_cast<IConnectionPoint*>(cpComp);
            auto* b = static_cast<IConnectionPoint*>(cpCtrl);
            a->connect(b);
            b->connect(a);
        }
    }

    impl_->component->activateBus(kAudio, kInput, 0, true);
    impl_->component->activateBus(kAudio, kInput, 1, true);
    impl_->component->activateBus(kAudio, kOutput, 0, true);
    impl_->component->setActive(true);

    ProcessSetup setup{};
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = (std::max)(blockSize, std::uint32_t{512});
    setup.sampleRate = sampleRate;
    impl_->processor->setupProcessing(setup);
    impl_->processor->setProcessing(true);
    impl_->sampleRate = sampleRate;
    std::fill(std::begin(impl_->silence), std::end(impl_->silence), 0.0f);
    impl_->loaded = true;
    impl_->paramStructureDirty.store(false, std::memory_order_relaxed);
    refreshParameterCache();
    return true;
}

bool Vst3Host::setSampleRate(double sampleRate) {
    if (!impl_->loaded || !impl_->processor) return false;
    if (std::fabs(sampleRate - impl_->sampleRate) < 0.5) return true;
    impl_->processor->setProcessing(false);
    ProcessSetup setup{};
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = 512;
    setup.sampleRate = sampleRate;
    const bool ok = impl_->processor->setupProcessing(setup) == kResultTrue;
    impl_->processor->setProcessing(true);
    if (ok) impl_->sampleRate = sampleRate;
    return ok;
}

void Vst3Host::unload() {
    if (!impl_->loaded) return;
    if (impl_->view) { impl_->view->removed(); impl_->view->release(); impl_->view = nullptr; }
    if (impl_->processor) impl_->processor->setProcessing(false);
    if (impl_->component) impl_->component->setActive(false);
    impl_->component = nullptr;
    impl_->controller = nullptr;
    impl_->processor = nullptr;
    impl_->provider.reset();
    impl_->module.reset();
    impl_->loaded = false;
}

std::uint32_t Vst3Host::parameterCount() const {
    return impl_->controller ? static_cast<std::uint32_t>(impl_->controller->getParameterCount()) : 0;
}

std::vector<ParamInfoView> Vst3Host::parameters() const {
    std::vector<ParamInfoView> out;
    if (!impl_->controller) return out;
    const auto count = parameterCount();
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        ParameterInfo info{};
        if (impl_->controller->getParameterInfo(static_cast<int32>(i), info) != kResultTrue) continue;
        std::string title;
        for (int c = 0; c < 128 && info.title[c] != 0; ++c) {
            title.push_back(static_cast<char>(info.title[c]));
        }
        out.push_back({static_cast<std::uint32_t>(info.id), title,
                       info.defaultNormalizedValue, 1.0});
    }
    return out;
}

bool Vst3Host::setParameter(std::uint32_t id, double normalized) {
    if (!impl_->controller) return false;
    impl_->handler.queue_.push(id, normalized);
    if (impl_->hostEditing) impl_->hostEditing->beginEditFromHost(id);
    const bool ok = impl_->controller->setParamNormalized(id, normalized) == kResultTrue;
    if (impl_->hostEditing) impl_->hostEditing->endEditFromHost(id);
    if (ok) impl_->lastParamValues_[id] = normalized;
    return ok;
}

double Vst3Host::getParameter(std::uint32_t id) const {
    return impl_->controller ? impl_->controller->getParamNormalized(id) : 0.0;
}

namespace {
// NI's VST3 returns kResultOk for the raw .ngrr stream but silently ignores it:
// getState() and every controller parameter stay unchanged. The audible preset
// settings are stored in the .ngrr XML <parameter> table and reach the DSP only
// through VST3 parameter automation (IParameterChanges in ProcessData).
// These VST3 IDs were confirmed on the live NI controller:
// 256 = Input Gain ("A"), 258 = Gate ("G"), 259 = Threshold ("T"),
// 260 = Master Volume ("MV").
struct NiParamMap { const char* niId; std::uint32_t vstId; };
constexpr NiParamMap kNiParamMap[] = {
    {"A", 257},  // VST param 256 = Preset Volume; 257 = Rack Input Gain (NI "A")
    {"G", 258}, {"T", 259}, {"MV", 260},
};
}  // namespace

bool Vst3Host::loadPreset(const std::string& path) {
    if (!impl_->loaded) return false;
    std::vector<char> blob;
    if (!NgrrLoader::extractState(path, blob)) return false;
    RawStream stream;
    stream.data = blob.data();
    stream.size = static_cast<TSize>(blob.size());
    impl_->lastSetStateResult = impl_->component->setState(&stream);
    impl_->lastPresetParamCount = 0;

    const auto params = NgrrLoader::extractParameters(path);
    for (const auto& p : params) {
        for (const auto& m : kNiParamMap) {
            if (p.id != m.niId) continue;
            if (setParameter(m.vstId, p.value)) ++impl_->lastPresetParamCount;
            break;
        }
    }
    refreshParameterCache();
    return impl_->lastSetStateResult == kResultOk ||
           impl_->lastSetStateResult == kResultTrue;
}

int Vst3Host::lastSetStateResult() const { return static_cast<int>(impl_->lastSetStateResult); }
int Vst3Host::lastPresetParamCount() const { return impl_->lastPresetParamCount; }
bool Vst3Host::lastSetStateOk() const {
    return lastSetStateResult() == kResultOk || lastSetStateResult() == kResultTrue;
}

std::vector<std::string> Vst3Host::scanPresets(const std::string& directory) const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".ngrr") {
            out.push_back(entry.path().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

void Vst3Host::processBlockStereo(const float* inL, const float* inR, float* outL, float* outR,
                                  std::int32_t numSamples) {
    if (!impl_->loaded || !impl_->processor) return;
    const int32 frames = std::min<std::int32_t>(numSamples, 512);
    std::fill(outL, outL + frames, 0.0f);
    std::fill(outR, outR + frames, 0.0f);
    // Distinct L/R input buffers: some plugins process channels in place or
    // on parallel threads; handing out the same pointer twice is unsafe.
    std::memcpy(impl_->inBufL, inL, static_cast<std::size_t>(frames) * sizeof(float));
    std::memcpy(impl_->inBufR, inR, static_cast<std::size_t>(frames) * sizeof(float));
    impl_->prepareProcess(impl_->inBufL, impl_->inBufR, outL, outR, frames);
    impl_->lastProcessResult = impl_->processor->process(impl_->processData);
    ++impl_->processCalls;
    for (int32 i = 0; i < impl_->outputSink.count_; ++i) {
        const auto& e = impl_->outputSink.entries[i];
        if (e.points > 0) impl_->outQueue_.push(static_cast<std::uint32_t>(e.id), e.value);
    }
}

void Vst3Host::processBlock(const float* monoIn, float* outL, float* outR,
                            std::int32_t numSamples) {
    processBlockStereo(monoIn, monoIn, outL, outR, numSamples);
}

namespace {
std::string string128ToUtf8(const Steinberg::Vst::String128& s) {
    std::string out;
    for (int i = 0; i < 128 && s[i] != 0; ++i) {
        const auto c = static_cast<char16_t>(s[i]);
        out.push_back(c < 128 ? static_cast<char>(c) : '?');
    }
    return out;
}
}  // namespace

void Vst3Host::refreshParameterCache() {
    impl_->paramCache_.clear();
    if (!impl_->controller) return;
    const int32 count = impl_->controller->getParameterCount();
    impl_->paramCache_.reserve(count > 0 ? static_cast<std::size_t>(count) : 0);
    for (int32 i = 0; i < count; ++i) {
        ParameterInfo info{};
        if (impl_->controller->getParameterInfo(i, info) != kResultTrue) continue;
        ParamCacheEntry e;
        e.id = static_cast<std::uint32_t>(info.id);
        e.title = string128ToUtf8(info.title);
        e.shortTitle = string128ToUtf8(info.shortTitle);
        e.units = string128ToUtf8(info.units);
        e.stepCount = info.stepCount;
        e.defaultNormalized = info.defaultNormalizedValue;
        e.unitId = info.unitId;
        e.flags = static_cast<int32>(info.flags);
        impl_->paramCache_.push_back(std::move(e));
        if (impl_->lastParamValues_.find(e.id) == impl_->lastParamValues_.end())
            impl_->lastParamValues_[e.id] = impl_->controller->getParamNormalized(info.id);
    }
}

const std::vector<ParamCacheEntry>& Vst3Host::parameterCache() const {
    return impl_->paramCache_;
}

bool Vst3Host::findParamByTitle(const std::string& title, std::uint32_t& outId) const {
    auto norm = [](const std::string& s) {
        std::string o;
        for (char c : s) {
            if (c == ' ' || c == '\t') continue;
            o.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        return o;
    };
    const std::string want = norm(title);
    for (const auto& e : impl_->paramCache_) {
        if (norm(e.title) == want) { outId = e.id; return true; }
    }
    return false;
}

std::string Vst3Host::paramValueString(std::uint32_t id) const {
    if (!impl_->controller) return {};
    Steinberg::Vst::String128 out{};
    if (impl_->controller->getParamStringByValue(id, getParameter(id), out) != kResultTrue)
        return {};
    return string128ToUtf8(out);
}

void Vst3Host::applyOutputParams() {
    if (impl_->paramStructureDirty.exchange(false, std::memory_order_relaxed))
        refreshParameterCache();
    if (!impl_->controller) return;
    ParamChange pc;
    int guard = 0;
    while (guard++ < 512 && impl_->outQueue_.pop(pc)) {
        const auto it = impl_->lastParamValues_.find(pc.id);
        if (it != impl_->lastParamValues_.end() && std::fabs(it->second - pc.value) < 1e-5)
            continue;
        impl_->lastParamValues_[pc.id] = pc.value;
        impl_->controller->setParamNormalized(pc.id, pc.value);
    }
}

void Vst3Host::requestEditorResize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    impl_->frame.pendingW.store(width, std::memory_order_relaxed);
    impl_->frame.pendingH.store(height, std::memory_order_relaxed);
    impl_->frame.hasPending.store(true, std::memory_order_relaxed);
}

void Vst3Host::setEditorCropOffset(int x, int y) {
    impl_->cropX = x;
    impl_->cropY = y;
    // Force re-apply at the new offset even if the size is unchanged.
    impl_->lastEditorW = 0;
    impl_->lastEditorH = 0;
}

bool Vst3Host::applyPendingEditorResize() {
    if (!impl_->view) return false;
    if (!impl_->frame.hasPending.load(std::memory_order_relaxed)) return false;
    if (impl_->applyingResize) return false;
    struct Guard {
        bool& flag;
        explicit Guard(bool& f) : flag(f) { flag = true; }
        ~Guard() { flag = false; }
    } guard(impl_->applyingResize);
    impl_->frame.hasPending.store(false, std::memory_order_relaxed);
    int w = impl_->frame.pendingW.load(std::memory_order_relaxed);
    int h = impl_->frame.pendingH.load(std::memory_order_relaxed);
    ViewRect target{0, 0, w, h};
    impl_->view->checkSizeConstraint(&target);
    w = target.getWidth();
    h = target.getHeight();
    // NI's editor lays out its rack for its native size; applying a smaller
    // onSize leaves the rack area blank. Never apply less than the view's
    // current native size (the container clips the overflow instead).
    ViewRect cur{};
    if (impl_->view->getSize(&cur) == kResultTrue) {
        w = (std::max)(w, cur.getWidth());
        h = (std::max)(h, cur.getHeight());
    }
    if (w <= 0 || h <= 0) return true;
    if (w == impl_->lastEditorW && h == impl_->lastEditorH) return true;
    HWND container = static_cast<HWND>(impl_->frame.parent);
    if (container) {
        HWND child = nullptr;
        EnumChildWindows(container,
                         [](HWND c, LPARAM lp) -> BOOL {
                             *reinterpret_cast<HWND*>(lp) = c;
                             return FALSE;
                         },
                         reinterpret_cast<LPARAM>(&child));
        if (child) MoveWindow(child, -impl_->cropX, -impl_->cropY, w, h, TRUE);
    }
    {
        std::ofstream lf(AppPaths::logPathStr("gui_diag.log"), std::ios::app);
        lf << "editorResize req=" << impl_->frame.pendingW.load() << "x"
           << impl_->frame.pendingH.load() << " applied=" << w << "x" << h
           << " crop=" << impl_->cropX << "," << impl_->cropY << "\n";
    }
    ViewRect applied{0, 0, w, h};
    impl_->view->onSize(&applied);
    impl_->lastEditorW = w;
    impl_->lastEditorH = h;
    return true;
}

bool Vst3Host::editorViewSize(int& widthOut, int& heightOut) const {
    widthOut = 0;
    heightOut = 0;
    if (!impl_->view) return false;
    ViewRect rect{};
    if (impl_->view->getSize(&rect) != kResultTrue) return false;
    widthOut = rect.getWidth();
    heightOut = rect.getHeight();
    return widthOut > 0 && heightOut > 0;
}

bool Vst3Host::saveSessionState(const std::string& path) {
    if (!impl_->loaded || !impl_->component) return false;
    MemoryStream stream;
    if (impl_->component->getState(&stream) != kResultTrue) return false;
    int64 size = 0;
    stream.tell(&size);
    stream.seek(0, IBStream::kIBSeekSet, nullptr);
    std::vector<char> data(static_cast<std::size_t>(size));
    int32 readBytes = 0;
    stream.read(data.data(), static_cast<int32>(data.size()), &readBytes);
    data.resize(static_cast<std::size_t>(readBytes));
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

bool Vst3Host::loadSessionState(const std::string& path) {
    if (!impl_->loaded || !impl_->component) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.empty()) return false;
    RawStream stream;
    stream.data = data.data();
    stream.size = static_cast<TSize>(data.size());
    const tresult res = impl_->component->setState(&stream);
    if (impl_->controller) {
        RawStream cstream;
        cstream.data = data.data();
        cstream.size = static_cast<TSize>(data.size());
        impl_->controller->setComponentState(&cstream);
    }
    const bool ok = res == kResultTrue || res == kResultOk;
    if (ok) refreshParameterCache();
    return ok;
}

bool Vst3Host::sessionStateInfo(std::size_t& sizeOut, std::uint64_t& hashOut) {
    sizeOut = 0;
    hashOut = 0;
    if (!impl_->loaded || !impl_->component) return false;
    MemoryStream stream;
    if (impl_->component->getState(&stream) != kResultTrue) return false;
    int64 size = 0;
    stream.tell(&size);
    stream.seek(0, IBStream::kIBSeekSet, nullptr);
    std::vector<char> data(static_cast<std::size_t>(size));
    int32 readBytes = 0;
    stream.read(data.data(), static_cast<int32>(data.size()), &readBytes);
    data.resize(static_cast<std::size_t>(readBytes));
    sizeOut = data.size();
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : data) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    hashOut = h;
    return true;
}

namespace {
// ABI-identical to Win32 DROPFILES (not visible with this SDK's defaults).
struct DropFilesHeader {
    DWORD pFiles;
    POINT pt;
    BOOL fNC;
    BOOL fWide;
};
HGLOBAL makeDropFilesGlobal(const std::wstring& widePath, POINT screenPt = POINT{0, 0}) {
    const SIZE_T cb = sizeof(DropFilesHeader) + (widePath.size() + 2) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, cb);
    if (!h) return nullptr;
    auto* df = static_cast<DropFilesHeader*>(GlobalLock(h));
    if (!df) {
        GlobalFree(h);
        return nullptr;
    }
    df->pFiles = sizeof(DropFilesHeader);
    df->pt.x = screenPt.x;
    df->pt.y = screenPt.y;
    df->fNC = FALSE;
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(df) + sizeof(DropFilesHeader), widePath.c_str(),
                (widePath.size() + 2) * sizeof(wchar_t));
    GlobalUnlock(h);
    return h;
}
}  // namespace

bool Vst3Host::loadPresetViaDrop(const std::string& path, bool oleOnly) {
    HWND container = static_cast<HWND>(impl_->frame.parent);
    if (!container || !impl_->view) return false;
    const std::wstring wide = std::filesystem::path(path).wstring();

    HWND dtWindow = nullptr;
    IDropTarget* dt = nullptr;
    if (oleFindDropTarget(container, dtWindow, &dt) && dt) {
        const bool ok = oleDropFiles(dtWindow, dt, wide);
        dt->Release();
        if (ok) return true;
    }
    if (oleOnly) return false;

    HWND target = nullptr;
    EnumChildWindows(container,
                     [](HWND c, LPARAM lp) -> BOOL {
                         *reinterpret_cast<HWND*>(lp) = c;
                         return FALSE;
                     },
                     reinterpret_cast<LPARAM>(&target));
    if (!target) target = container;
    POINT center{0, 0};
    RECT wr{};
    if (GetWindowRect(target, &wr)) {
        center.x = (wr.left + wr.right) / 2;
        center.y = (wr.top + wr.bottom) / 2;
    }
    HGLOBAL h = makeDropFilesGlobal(wide, center);
    if (!h) return false;
    if (PostMessageW(target, WM_DROPFILES, reinterpret_cast<WPARAM>(h), 0))
        return true;
    GlobalFree(h);
    return false;
}

bool Vst3Host::loadPresetViaOleDropAt(const std::string& path, int clientX, int clientY) {
    HWND container = static_cast<HWND>(impl_->frame.parent);
    if (!container || !impl_->view) return false;
    HWND dtWindow = nullptr;
    IDropTarget* dt = nullptr;
    if (!oleFindDropTarget(container, dtWindow, &dt) || !dt) return false;
    const bool ok = oleDropFilesAt(dtWindow, dt, std::filesystem::path(path).wstring(), clientX, clientY);
    dt->Release();
    return ok;
}

bool Vst3Host::componentParamSignature(std::uint64_t& hashOut, std::size_t& countOut) const {
    hashOut = 1469598103934665603ULL;
    countOut = 0;
    auto mix = [&](const std::string& s) {
        for (unsigned char c : s) {
            hashOut ^= c;
            hashOut *= 1099511628211ULL;
        }
    };
    for (const auto& e : impl_->paramCache_) {
        if (e.id < 17 || e.id > 256) continue;
        ++countOut;
        mix(std::to_string(e.id));
        mix(e.title);
    }
    return true;
}

std::string Vst3Host::describeEditorWindows() const {
    HWND container = static_cast<HWND>(impl_->frame.parent);
    return container ? ::describeEditorWindows(container) : std::string();
}

bool Vst3Host::openEditor(void* parentWindow) {
    if (!impl_->controller) return false;
    // IPlugView is NOT obtained by QI on the controller (returns kNoInterface
    // on NI); the Steinberg contract is IEditController::createView("editor").
    impl_->view = impl_->controller->createView("editor");
    if (!impl_->view) return false;
    impl_->frame.parent = parentWindow;
    impl_->view->setFrame(&impl_->frame);
    const tresult att = impl_->view->attached(parentWindow, kPlatformTypeHWND);
    if (att == kResultTrue) {
        impl_->view->onFocus(true);
        void* scalePtr = nullptr;
        if (impl_->view->queryInterface(IPlugViewContentScaleSupport::iid, &scalePtr) == kResultTrue &&
            scalePtr) {
            static_cast<IPlugViewContentScaleSupport*>(scalePtr)->setContentScaleFactor(1.0);
        }
    }
    return att == kResultTrue;
}


bool Vst3Host::resizeEditor(int width, int height) {
    if (!impl_->view) return false;
    ViewRect rect{0, 0, static_cast<int32>(width), static_cast<int32>(height)};
    return impl_->view->onSize(&rect) == kResultTrue;
}


tresult Vst3Host::lastProcessResult() const { return impl_->lastProcessResult; }
int Vst3Host::processCalls() const { return impl_->processCalls; }


int Vst3Host::processBlockRET(const float* monoIn, float* outL, float* outR,
                              std::int32_t numSamples) {
    processBlock(monoIn, outL, outR, numSamples);
    return static_cast<int>(lastProcessResult());
}
