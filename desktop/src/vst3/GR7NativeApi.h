#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class Vst3Host;

struct RackModuleInfo {
    std::string name;
    int slotIndex = -1;
    bool bypass = false;
    std::uint32_t paramIdMin = 0;
    std::uint32_t paramIdMax = 0;
};

struct ParamValueInfo {
    std::uint32_t id = 0;
    std::string title;
    double value = 0.0;          // normalized, via getParameter
    std::string valueString;     // formatted via getParamStringByValue
    std::int32_t unitId = 0;
};

// Native-feeling facade over the proven VST3 mechanisms for preset loading.
//
// Reality check (verified empirically, see .opencode/sync-issues.md):
// NI's editor accepts synthetic drops only as metadata; the rack modules
// themselves do not load from a dropped .ngrr. The mechanism that does
// restore a full rack is the binary VST3 session state captured from a
// preset once loaded inside the editor (`.vst3state` cache). Internal
// NI loader/rack-manager functions were not found to be safely callable
// from the host (Qt/C++ internals, addresses differ between the
// standalone app and the .vst3 build), so this API deliberately uses
// only public VST3 interfaces: IComponent::setState/getState,
// IEditController::setComponentState/setParamNormalized and the editor
// drop. All methods must be called on the UI thread.
//
// RE cross-check exe <-> vst3 (Ghidra, both programs analyzed):
// - vst3 FUN_180b993a0 (RVA 0xb993a0) == exe FUN_140bcc9c0: NI
//   Engine::setState is an internal engine state machine (state enum
//   1/2/3 in param_2, flags at +0x388/+0x390, NotificationData broadcast
//   on change), NOT the VST3 IComponent::setState stream parser.
// - vst3 FUN_18054d790 (RVA 0x54d790) == exe FUN_14054a810: "Could not
//   load preset {}/Could not save repository {}" lives in the
//   NI::RIG::NIS::RackRepository add/load path; it operates on live
//   repository/browser C++ objects (std::string/Qt types, vftables).
// - getState() output is NI's serialized "#NI#CS#Document##NI#
//   SoundShell#Sound#" object stream ("-in-" header, reversed-
//   name "atad" chunks with zlib payloads: ssnd/info/prst/guis).
//   Branch A (verified 2026-12-13, see docs/GR7_STATE_RESEARCH.md):
//   the preset document chunk ("zlibprst") is an LMX-wrapped preset
//   XML identical in structure to the DSIN id=109 payload stored
//   uncompressed inside .ngrr containers. Transplanting that payload
//   into a template state's prst chunk (other chunks copied verbatim,
//   prst recompressed as fixed-Huffman literal deflate) yields a stream
//   that NI
//   accepts through IComponent::setState: rack modules load, DSP
//   output changes (verified RMS/max_abs_diff on uncached presets).
// Direct calls into these functions would additionally require live
// instances of NI's internal objects (browser controller, repository),
// which are not reachable or constructible via public VST3 interfaces.
// verifyBuildAnchors() therefore only LOCATES the two functions by AOB
// pattern in the loaded module (build verification), never calls them.
class GR7NativeApi {
public:
    explicit GR7NativeApi(Vst3Host& host) : host_(host) {}

    // Cache hit -> loadSessionState. Miss -> Branch A assembly:
    // build a valid -in- stream from the .ngrr LMX preset payload and a
    // template state, write it as the preset's .vst3state cache, then
    // loadSessionState. Assembly failure falls back to raw loadPreset +
    // editor drop (best effort). Returns true when a load path ran.
    bool loadPresetFromFile(const std::filesystem::path& ngrrPath);

    // Creates the .vst3state cache for a preset by pure host-side
    // assembly (no GUI interaction), if missing. True when a valid
    // cache exists afterwards.
    bool ensurePresetCached(const std::filesystem::path& ngrrPath);

    // Builds a complete -in- state stream: template header/chunks with
    // the "zlibprst" payload replaced by the .ngrr LMX document.
    // Static and host-free so it is unit-testable; templateBytes are
    // any previously captured -in- stream.
    static bool assembleStateFromNgrr(const std::filesystem::path& ngrrPath,
                                      const std::string& templateStateBytes,
                                      std::string& outStateBytes);

    // Current parameter table (IDs 17..260) with normalized values and
    // formatted strings via getParamStringByValue. UI thread only.
    std::vector<ParamValueInfo> getParameterList() const;
    bool hasCachedState(const std::filesystem::path& ngrrPath) const;
    // Capture current component state and bind it to the given preset.
    bool captureStateForPreset(const std::filesystem::path& ngrrPath);
    std::string stateCachePathFor(const std::filesystem::path& ngrrPath) const;

    // Snapshot of dynamic component parameters (IDs 17..256) for change
    // detection: FNV hash over "id+title" of every dynamic parameter.
    bool componentSignature(std::uint64_t& hashOut, std::size_t& countOut) const;
    bool sessionInfo(std::size_t& sizeOut, std::uint64_t& hashOut) const;

    // Best-effort module list derived from the dynamic parameter cache:
    // NI titles dynamic params as placeholders ("P018"...) with unitId 0,
    // so this returns an empty list until real titles appear after a
    // module-full state load. Bypass state is not exposed via VST3
    // parameters we can read here, so it defaults to false.
    std::vector<RackModuleInfo> getCurrentRackModules() const;

    // Not safely callable from the host (no verified internal entry
    // points): always return false so callers surface a real limitation
    // instead of crashing inside the plug-in.
    bool addModule(const std::string& moduleName, int slotIndex = -1);
    bool removeModule(int slotIndex);
    bool setModuleBypass(int slotIndex, bool bypass);

    // True when the plug-in build is the expected Guitar Rig 7 VST3.
    bool isSupportedBuild() const;

    // Locates the two RE-verified internal anchor functions in the
    // loaded plug-in module by AOB pattern scan (exactly one match
    // each required) and returns their RVAs. Diagnostic/build
    // verification only: the functions are never called (see header).
    bool verifyBuildAnchors(std::uintptr_t& engineSetStateRva,
                            std::uintptr_t& rackRepositoryRva) const;

private:
    Vst3Host& host_;
};
