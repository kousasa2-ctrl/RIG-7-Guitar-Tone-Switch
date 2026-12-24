#include <windows.h>
#include <shellapi.h>
#include "AppPaths.h"

#include <fstream>
#include <string>
#include <vector>

int rig_pk_main(int argc, char** argv);

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    const wchar_t* cmdLine = GetCommandLineW();
    const bool smoke = cmdLine && (wcsstr(cmdLine, L"--smoke-ui") != nullptr || wcsstr(cmdLine, L"--smoke-open-amps") != nullptr || wcsstr(cmdLine, L"--smoke-fretboard-teacher") != nullptr || wcsstr(cmdLine, L"--smoke-fretboard-monitor") != nullptr);

    static char smokeArg[] = "--smoke-ui";
    static char* smokeArgs[] = {nullptr, smokeArg};
    static std::vector<std::string> argStorage;
    static std::vector<char*> argPtrs;
    int argc = 0;
    char** argv = nullptr;
    if (smoke) {
        argc = 2;
        argv = smokeArgs;
    } else {
        int wargc = 0;
        wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        argStorage.reserve(wargc > 0 ? static_cast<std::size_t>(wargc) : 0);
        for (int i = 0; i < wargc; ++i) {
            const int need = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string s;
            if (need > 1) {
                s.resize(static_cast<std::size_t>(need - 1));
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), need, nullptr, nullptr);
            }
            argStorage.push_back(std::move(s));
        }
        argPtrs.reserve(argStorage.size());
        for (auto& s : argStorage) argPtrs.push_back(s.data());
        argc = static_cast<int>(argStorage.size());
        argv = argPtrs.data();
    }

    std::ofstream d(AppPaths::logPathStr("winmain_diag.log"), std::ios::app);
    d << "enter\n";
    d.flush();
    // Per-monitor DPI awareness v2: DPI_AWARENESS_CONTEXT value -4.
    HMODULE user32 = LoadLibraryW(L"user32.dll");
    if (user32) {
        using SetDpiFn = BOOL(WINAPI*)(void*);
        auto fn = reinterpret_cast<SetDpiFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn) fn(reinterpret_cast<void*>(static_cast<intptr_t>(-4)));
    }
    d << "calling main\n";
    d.flush();
    int rc = rig_pk_main(argc, argv);
    d << "rc=" << rc << "\n";
    return rc;
}
