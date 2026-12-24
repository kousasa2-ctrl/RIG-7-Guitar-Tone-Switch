#include <windows.h>

#include "api/RigCommandBus.h"
#include "AppPaths.h"
#include "core/Logger.h"
#include "audio/AudioEngine.h"
#include "net/RigNetBridge.h"
#include "ui/MainWindow.h"
#include <fstream>
#include <filesystem>
#include "presets/NgrrLoader.h"
#include "vst3/GR7NativeApi.h"
#include "vst3/Vst3Host.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

int rig_pk_main(int argc, char** argv) {
    riglog::init();
    riglog::installCrashHandler();
    riglog::setLastStage("rig_pk_main:enter");
    riglog::info("rig_pk start");
    std::ofstream d(AppPaths::logPathStr("app_diag.log"), std::ios::app);
    d << "enter argc=" << argc << "\n";
    std::cout << "rig_pk C++20 — native VST3 host test\n\n";
    auto findDefaultPlugin = []() -> std::string {
        const std::string local =
            (AppPaths::exeDir() / "plugins" / "Guitar Rig 7.vst3").string();
        if (std::filesystem::exists(local)) return local;
        const std::string preferred =
            R"(C:\Program Files\Common Files\VST3\Guitar Rig 7.vst3)";
        if (std::filesystem::exists(preferred)) return preferred;
        std::error_code ec;
        const std::string root = R"(C:\Program Files\Common Files\VST3)";
        for (const auto& e : std::filesystem::recursive_directory_iterator(root, ec)) {
            if (e.is_regular_file(ec) && e.path().extension() == ".vst3") {
                const std::string name = e.path().filename().string();
                if (name.find("Guitar Rig") != std::string::npos ||
                    name.find("NI") != std::string::npos)
                    return e.path().string();
            }
        }
        const std::string legacy = R"(E:\rig\legacy_python\plugins\Guitar Rig 7.vst3)";
        if (std::filesystem::exists(legacy)) return legacy;
        return {};
    };
    bool smokeUi = false;
    bool smokeOpenAmps = false;
    bool smokeFretboardTeacher = false;
    bool smokeFretboardMonitor = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i] ? argv[i] : "";
        if (a == "--smoke-ui") smokeUi = true;
        if (a == "--smoke-open-amps") { smokeUi = true; smokeOpenAmps = true; }
        if (a == "--smoke-fretboard-teacher") { smokeUi = true; smokeFretboardTeacher = true; }
        if (a == "--smoke-fretboard-monitor") { smokeUi = true; smokeFretboardMonitor = true; }
    }
    const std::string pluginPath = (argc > 1 && !smokeUi) ? argv[1] : findDefaultPlugin();
    std::string presetScanLog;
    std::filesystem::path presetDirPath;
    if (argc > 2) {
        presetDirPath = std::filesystem::path(argv[2]);
        presetScanLog = std::string("[arg]        ") + presetDirPath.string() + "\n";
    } else {
        presetDirPath = AppPaths::findPresetDir(&presetScanLog);
    }
    const std::string presetDir = presetDirPath.string();

    if (argc >= 3 && std::string(argv[1]) == "--test-preset-load") {
        const std::string presetPath = argv[2];
        const std::string plug = (argc >= 4) ? argv[3] : findDefaultPlugin();
        Vst3Host thost;
        if (!thost.load(plug, 48000.0, 512)) {
            std::cout << "DROPTEST load failed\n";
            return 3;
        }
        std::size_t s0 = 0;
        std::uint64_t h0 = 0;
        thost.sessionStateInfo(s0, h0);
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = L"RigPkDropTestMain";
        RegisterClassExW(&wc);
        HWND main = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                    0, 0, 1900, 1100, nullptr, nullptr, inst, nullptr);
        ShowWindow(main, SW_SHOW);
        WNDCLASSEXW pc{};
        pc.cbSize = sizeof(pc);
        pc.style = CS_HREDRAW | CS_VREDRAW;
        pc.lpfnWndProc = DefWindowProcW;
        pc.hInstance = inst;
        pc.lpszClassName = L"RigPkDropTestContainer";
        RegisterClassExW(&pc);
        HWND cont = CreateWindowExW(0, pc.lpszClassName, L"",
                                    WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                    0, 0, 1900, 1100, main, nullptr, inst, nullptr);
        thost.openEditor(cont);
        auto pump = [&](int ms) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < end) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                Sleep(5);
            }
        };
        pump(800);
        std::size_t s1 = 0;
        std::uint64_t h1 = 0;
        std::uint64_t sg0 = 0, sg1 = 0;
        std::size_t sc0 = 0, sc1 = 0;
        thost.componentParamSignature(sg0, sc0);
        auto refreshAfter = [&]() {
            thost.sessionStateInfo(s1, h1);
            thost.componentParamSignature(sg1, sc1);
        };
        auto isChanged = [&]() {
            return s1 > s0 + 100 || sg1 != sg0 || sc1 != sc0;
        };
        bool posted = false;
        bool changed = false;
        const int dropPoints[][2] = {{100, 300}, {800, 300}, {100, 30}, {800, 600}};
        for (const auto& pt : dropPoints) {
            posted = thost.loadPresetViaOleDropAt(presetPath, pt[0], pt[1]) || posted;
            pump(500);
            refreshAfter();
            changed = isChanged();
            std::cout << "DROPPOINT x=" << pt[0] << " y=" << pt[1]
                      << " size=" << s1 << " sig=" << sg1 << "/" << sc1
                      << " changed=" << changed << "\n";
            if (changed) break;
        }
        if (!changed) {
            posted = thost.loadPresetViaDrop(presetPath, false) || posted;
            pump(600);
            refreshAfter();
            changed = isChanged();
        }
        if (!changed) {
            std::cout << "EDITORWINDOWS:\n" << thost.describeEditorWindows();
        }
        std::string cacheMsg = "none";
        if (changed) {
            std::filesystem::path pp(presetPath);
            std::string stem = pp.stem().string();
            for (char& c : stem) {
                const bool okc = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                                 (c >= 'a' && c <= 'z') || c == '-' || c == '_';
                if (!okc) c = '_';
            }
            std::uint64_t hh = 1469598103934665603ULL;
            for (unsigned char c : presetPath) {
                hh ^= c;
                hh *= 1099511628211ULL;
            }
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(hh));
            std::filesystem::path dir = AppPaths::assetPath("preset_states");
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string cachePath = (dir / (stem + "_" + buf + ".vst3state")).string();
            if (thost.saveSessionState(cachePath)) cacheMsg = cachePath;
        }
        std::cout << "DROPTEST posted=" << posted
                  << " before_size=" << s0 << " before_hash=" << h0
                  << " after_size=" << s1 << " after_hash=" << h1
                  << " sig_before=" << sg0 << "/" << sc0
                  << " sig_after=" << sg1 << "/" << sc1
                  << " changed=" << changed
                  << " params=" << thost.parameterCache().size()
                  << " cache=" << cacheMsg << "\n";
        DestroyWindow(main);
        return changed ? 0 : 4;
    }

    if (argc >= 3 && std::string(argv[1]) == "--test-state-audio") {
        const std::string statePath = argv[2];
        const std::string plug = (argc >= 4) ? argv[3] : findDefaultPlugin();
        Vst3Host thost;
        if (!thost.load(plug, 48000.0, 512)) {
            std::cout << "STATEAUDIO load failed\n";
            return 3;
        }
        GR7NativeApi api(thost);
        auto renderRms = [&](std::vector<float>& outL, std::vector<float>& outR) {
            const int total = 48000;
            outL.assign(total, 0.0f);
            outR.assign(total, 0.0f);
            std::uint32_t seed = 12345;
            std::vector<float> inBlock(512), lBlock(512), rBlock(512);
            for (int base = 0; base < total; base += 512) {
                const int n = (std::min)(512, total - base);
                for (int i = 0; i < n; ++i) {
                    seed = seed * 1664525u + 1013904223u;
                    inBlock[i] = (static_cast<float>((seed >> 8) & 0xFFFF) / 32767.0f - 1.0f) * 0.5f;
                }
                thost.processBlock(inBlock.data(), lBlock.data(), rBlock.data(), n);
                for (int i = 0; i < n; ++i) {
                    outL[base + i] = lBlock[i];
                    outR[base + i] = rBlock[i];
                }
            }
            double acc = 0.0;
            for (std::size_t i = 0; i < outL.size(); ++i)
                acc += static_cast<double>(outL[i]) * outL[i] + static_cast<double>(outR[i]) * outR[i];
            return std::sqrt(acc / static_cast<double>(outL.size() * 2));
        };
        std::size_t s0 = 0, s1 = 0;
        std::uint64_t h0 = 0, h1 = 0, sg0 = 0, sg1 = 0;
        std::size_t sc0 = 0, sc1 = 0;
        api.sessionInfo(s0, h0);
        api.componentSignature(sg0, sc0);
        // Editor-attached like the real app: GR7's controller only
        // accepts component state reliably with a view attached.
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = L"RigPkStateAudioMain";
        RegisterClassExW(&wc);
        HWND main = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                    0, 0, 1900, 1100, nullptr, nullptr, inst, nullptr);
        ShowWindow(main, SW_SHOW);
        WNDCLASSEXW pc{};
        pc.cbSize = sizeof(pc);
        pc.style = CS_HREDRAW | CS_VREDRAW;
        pc.lpfnWndProc = DefWindowProcW;
        pc.hInstance = inst;
        pc.lpszClassName = L"RigPkStateAudioContainer";
        RegisterClassExW(&pc);
        HWND cont = CreateWindowExW(0, pc.lpszClassName, L"",
                                    WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                    0, 0, 1900, 1100, main, nullptr, inst, nullptr);
        thost.openEditor(cont);
        auto pump = [&](int ms) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < end) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                Sleep(5);
            }
        };
        pump(2500);
        std::vector<float> beforeL, beforeR;
        const double rmsBefore = renderRms(beforeL, beforeR);
        const bool loaded = thost.loadSessionState(statePath);
        pump(600);
        api.sessionInfo(s1, h1);
        api.componentSignature(sg1, sc1);
        std::vector<float> afterL, afterR;
        const double rmsAfter = renderRms(afterL, afterR);
        double maxDiff = 0.0;
        for (std::size_t i = 0; i < beforeL.size(); ++i) {
            maxDiff = (std::max)(maxDiff, static_cast<double>(std::fabs(afterL[i] - beforeL[i])));
            maxDiff = (std::max)(maxDiff, static_cast<double>(std::fabs(afterR[i] - beforeR[i])));
        }
        std::cout << "STATEAUDIO loaded=" << loaded
                  << " size=" << s0 << "->" << s1
                  << " hash=" << h0 << "->" << h1
                  << " sig=" << sg0 << "/" << sc0 << "->" << sg1 << "/" << sc1
                  << " modules=" << api.getCurrentRackModules().size()
                  << " rms_before=" << rmsBefore
                  << " rms_after=" << rmsAfter
                  << " max_abs_diff=" << maxDiff << "\n";
        const bool ok = loaded && s1 > 4500 && maxDiff > 1e-4;
        return ok ? 0 : 5;
    }

    if (argc >= 3 && std::string(argv[1]) == "--test-native-preset") {
        const std::string firstPreset = argv[2];
        const std::string plug = (argc >= 4) ? argv[3] : findDefaultPlugin();
        Vst3Host thost;
        if (!thost.load(plug, 48000.0, 512)) {
            std::cout << "NATIVETEST load failed\n";
            return 3;
        }
        GR7NativeApi api(thost);
        std::uintptr_t engineRva = 0, repoRva = 0;
        const bool anchorsOk = api.verifyBuildAnchors(engineRva, repoRva);
        std::cout << "NATIVETEST supported=" << api.isSupportedBuild()
                  << " anchors=" << anchorsOk
                  << std::hex << " engineRva=0x" << engineRva
                  << " repoRva=0x" << repoRva << std::dec
                  << " module=" << thost.loadedModulePath() << "\n";
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = L"RigPkNativeTestMain";
        RegisterClassExW(&wc);
        HWND main = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                    0, 0, 1900, 1100, nullptr, nullptr, inst, nullptr);
        ShowWindow(main, SW_SHOW);
        WNDCLASSEXW pc{};
        pc.cbSize = sizeof(pc);
        pc.style = CS_HREDRAW | CS_VREDRAW;
        pc.lpfnWndProc = DefWindowProcW;
        pc.hInstance = inst;
        pc.lpszClassName = L"RigPkNativeTestContainer";
        RegisterClassExW(&pc);
        HWND cont = CreateWindowExW(0, pc.lpszClassName, L"",
                                    WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                    0, 0, 1900, 1100, main, nullptr, inst, nullptr);
        thost.openEditor(cont);
        auto pump = [&](int ms) {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            while (std::chrono::steady_clock::now() < end) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                Sleep(5);
            }
        };
        pump(800);
        std::vector<std::string> seq;
        seq.push_back(firstPreset);
        {
            std::vector<std::string> others;
            std::error_code ec;
            const auto dir = std::filesystem::path(firstPreset).parent_path();
            for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                if (e.path().extension() == ".ngrr" && e.path().string() != firstPreset)
                    others.push_back(e.path().string());
            }
            std::sort(others.begin(), others.end());
            for (std::size_t i = 0; i < others.size() && seq.size() < 5; ++i)
                seq.push_back(others[i]);
        }
        bool firstChanged = false;
        for (std::size_t i = 0; i < seq.size(); ++i) {
            std::size_t s0 = 0, s1 = 0;
            std::uint64_t h0 = 0, h1 = 0, sg0 = 0, sg1 = 0;
            std::size_t sc0 = 0, sc1 = 0;
            api.sessionInfo(s0, h0);
            api.componentSignature(sg0, sc0);
            const bool req = api.loadPresetFromFile(seq[i]);
            pump(600);
            api.sessionInfo(s1, h1);
            api.componentSignature(sg1, sc1);
            const bool changed = (s1 > s0 + 100) || sg1 != sg0 || sc1 != sc0;
            if (i == 0) firstChanged = changed;
            std::cout << "NATIVETEST preset=" << std::filesystem::path(seq[i]).stem().string()
                      << " requested=" << req
                      << " size=" << s0 << "->" << s1
                      << " sig=" << sg0 << "/" << sc0 << "->" << sg1 << "/" << sc1
                      << " changed=" << changed << "\n";
        }
        std::cout << "NATIVETEST modules=" << api.getCurrentRackModules().size() << "\n";
        {
            int shown = 0;
            for (const auto& e : thost.parameterCache()) {
                if (e.id < 17 || e.id > 256) continue;
                std::cout << "DYNPARAM id=" << e.id << " unit=" << e.unitId
                          << " title=" << e.title << "\n";
                if (++shown >= 15) break;
            }
        }
        DestroyWindow(main);
        return firstChanged ? 0 : 4;
    }

    Vst3Host host;
    bool pluginLoaded = false;
    if (!pluginPath.empty()) {
        pluginLoaded = host.load(pluginPath, 48000.0, 256);
        if (pluginLoaded) {
            std::cout << "VST3 loaded: " << pluginPath << "\n";
            std::cout << "Parameters: " << host.parameterCount() << "\n";
        }
    }
    if (!pluginLoaded) {
        std::cout << "VST3 not found, using TestTone 440 Hz\n";
        if (argc > 1 && !smokeUi) return 1;
    }

    // Log preset dir scan (all checked paths) for diagnostics on any PC.
    riglog::info(std::string("Preset dir scan (candidates):\n") + presetScanLog);
    riglog::info(std::string("Preset dir selected: ") + presetDir);
    std::cout << "Preset dir: " << presetDir << "\n";
    std::cout << "Preset scan:\n" << presetScanLog << "\n";
    auto presets = NgrrLoader::scan(presetDir);
    riglog::info(std::string("Presets found: ") + std::to_string(presets.size()) + " in " + presetDir);
    std::cout << "Presets found: " << presets.size() << "\n";
    if (!presets.empty()) {
        std::cout << "  first: " << presets.front() << "\n";
        std::cout << "  load: " << (host.loadPreset(presets.front()) ? "OK" : "FAIL") << "\n";
    }

    std::vector<float> in(512), outL(512), outR(512);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.25f * std::sin(2.0 * 3.141592653589793 * 440.0 * i / 48000.0);
    }
    for (int block = 0; block < 20; ++block) {
        host.processBlock(in.data(), outL.data(), outR.data(), 512);
    }
    double sum = 0.0;
    float peak = 0.0f;
    for (float v : outL) {
        sum += static_cast<double>(v) * v;
        peak = (std::max)(peak, (std::fabs)(v));
    }
    for (float v : outR) peak = (std::max)(peak, (std::fabs)(v));
    const double rms = std::sqrt(sum / outL.size());
    std::cout << "Output RMS: " << rms << " Peak: " << peak << "\n";
    if (!(rms > 0.0)) {
        std::cerr << "ERROR: zero RMS\n";
        return 2;
    }

    AudioEngine engine;
    engine.initialize();
    std::cout << "Audio devices: " << engine.enumerateDevices().size() << "\n";
    if (argc <= 1 || smokeUi) {
        d << "before window\n"; d.flush();
        MainWindow window;
        window.presetsDir_ = presetDir;
        if (smokeUi) window.smoke = true;
        if (smokeOpenAmps) window.smokeOpenAmps_ = true;
        if (smokeFretboardTeacher) window.smokeFretboardTeacher_ = true;
        if (smokeFretboardMonitor) { window.smokeFretboardTeacher_ = true; window.smokeFretboardMonitor_ = true; }
        window.initialMode = pluginLoaded ? AudioMode::Vst3Process : AudioMode::TestTone;
        if (!window.create(host, engine, presets)) return 3;
        window.run();
        return 0;
    }
    std::cout << "VST3_TEST_OK\n";
    return 0;
}
