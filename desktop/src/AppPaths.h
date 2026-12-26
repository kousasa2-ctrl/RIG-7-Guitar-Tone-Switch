#pragma once

#include <filesystem>
#include <cctype>
#include <string>
#include <vector>

#include <windows.h>

// Portable path resolution: everything the app reads/writes lives
// relative to the executable (friend bundle) with dev fallbacks so the
// existing build/tests keep working unchanged:
//   1. <exeDir>/assets            (portable bundle layout)
//   2. <exeDir>/../assets
//   3. <exeDir>/../../assets      (dev build: build/Release -> project root)
//   4. <cwd>/assets               (run from the project root)
namespace AppPaths {

inline std::filesystem::path exeDir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::filesystem::current_path();
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

inline bool isDirectory(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec);
}

inline std::filesystem::path cwdDir() {
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

inline std::filesystem::path assetDir() {
    const std::filesystem::path exe = exeDir();
    const std::filesystem::path candidates[] = {
        exe / "assets",
        exe / ".." / "assets",
        exe / ".." / ".." / "assets",
        std::filesystem::current_path() / "assets",
    };
    // Prefer a candidate that actually contains presets_db (or a known CSV).
    for (const auto& c : candidates) {
        std::error_code ec;
        const std::filesystem::path norm = c.lexically_normal();
        if (!std::filesystem::exists(norm, ec)) continue;
        const auto pdb = norm / "presets_db";
        if (std::filesystem::exists(pdb / "instruments.csv", ec) ||
            std::filesystem::exists(pdb / "1_Input_Sources.csv", ec) ||
            std::filesystem::exists(norm / "instruments.csv", ec) ||
            std::filesystem::exists(norm / "1_Input_Sources.csv", ec) ||
            std::filesystem::is_directory(pdb, ec)) {
            return norm;
        }
    }
    // Fallback: first existing assets dir.
    for (const auto& c : candidates) {
        std::error_code ec;
        const std::filesystem::path norm = c.lexically_normal();
        if (std::filesystem::exists(norm, ec)) return norm;
    }
    return (exe / "assets").lexically_normal();
}

// Returns candidate asset dirs (normalized) in the resolution order, for diagnostics.
inline std::vector<std::filesystem::path> assetDirCandidates() {
    const std::filesystem::path exe = exeDir();
    return {
        (exe / "assets").lexically_normal(),
        (exe / ".." / "assets").lexically_normal(),
        (exe / ".." / ".." / "assets").lexically_normal(),
        (std::filesystem::current_path() / "assets").lexically_normal(),
    };
}

inline std::filesystem::path assetPath(const char* relative) {
    return assetDir() / relative;
}
inline std::string assetPathStr(const char* relative) {
    return assetPath(relative).string();
}

// Log file under <exeDir>/logs (created on demand).
inline std::string logPathStr(const char* fileName) {
    const std::filesystem::path dir = exeDir() / "logs";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return (dir / fileName).string();
}

inline int countNgrr(const std::filesystem::path& dir, int maxDepth = 3, int limit = 5000) {
    std::error_code ec;
    if (dir.empty() || !std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) return 0;
    int count = 0;
    std::vector<std::pair<std::filesystem::path,int>> stack;
    stack.push_back({dir, 0});
    while (!stack.empty()) {
        auto [cur, depth] = stack.back();
        stack.pop_back();
        for (const auto& e : std::filesystem::directory_iterator(cur, ec)) {
            if (ec) { ec.clear(); continue; }
            if (e.is_regular_file(ec)) {
                auto ext = e.path().extension().string();
                for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
                if (ext == ".ngrr") {
                    ++count;
                    if (count >= limit) return count;
                }
            } else if (e.is_directory(ec) && depth < maxDepth) {
                stack.push_back({e.path(), depth + 1});
            }
        }
    }
    return count;
}

inline bool dirHasNgrr(const std::filesystem::path& dir, int maxDepth = 2) {
    return countNgrr(dir, maxDepth, 1) > 0;
}

// Candidate .ngrr preset directories in priority order (no hardcoded user/drive).
inline std::vector<std::filesystem::path> presetDirCandidates() {
    std::vector<std::filesystem::path> out;
    auto push = [&](std::filesystem::path p) {
        if (p.empty()) return;
        p = p.lexically_normal();
        for (const auto& x : out) if (x == p) return;
        out.push_back(p);
    };

    const auto exe = exeDir();
    push(exe / "presets");
    push(exe / "assets" / "presets");

    const char* pub = std::getenv("PUBLIC");
    if (pub && *pub) {
        const std::filesystem::path pd(pub);
        push(pd / "Documents" / "Native Instruments" / "Guitar Rig 7" / "Rack Presets");
        push(pd / "Documents" / "Native Instruments" / "Guitar Rig 7" / "Sounds" / "Guitar Rig 7");
        push(pd / "Documents" / "Native Instruments" / "Guitar Rig 7");
    }

    const char* up = std::getenv("USERPROFILE");
    if (up && *up) {
        const std::filesystem::path u(up);
        push(u / "Documents" / "Native Instruments" / "Guitar Rig 7" / "Rack Presets");
        push(u / "Documents" / "Native Instruments" / "User Content" / "Guitar Rig 7" / "Rack Presets");
        push(u / "Documents" / "Native Instruments" / "Guitar Rig 7");
    }

    const char* cf = std::getenv("COMMONPROGRAMFILES");
    if (cf && *cf) push(std::filesystem::path(cf) / "Native Instruments" / "Guitar Rig 7");
    const char* pd2 = std::getenv("ProgramData");
    if (pd2 && *pd2) push(std::filesystem::path(pd2) / "Native Instruments" / "Guitar Rig 7");

    // Нет хардкода пользовательских путей/дисков. Все кандидаты разрешаются
    // через переменные окружения (PUBLIC/USERPROFILE/COMMONPROGRAMFILES/ProgramData)
    // и относительно .exe. На чужой машине без Guitar Rig 7 список просто будет пустым.
    return out;
}

// Find preset dir containing .ngrr files. Prefers the directory with the most
// presets (so a full factory/library catalog beats a 1-file User Content folder).
// Logs candidates with counts.
inline std::filesystem::path findPresetDir(std::string* outLog = nullptr) {
    const auto candidates = presetDirCandidates();
    std::string log;
    std::filesystem::path best;
    int bestCount = 0;
    for (const auto& c : candidates) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(c, ec);
        const int n = exists ? countNgrr(c, 3) : 0;
        log += std::string(exists ? "[exists]" : "[missing]");
        if (n > 0) log += "[ngrr=" + std::to_string(n) + "] ";
        else       log += "        ";
        log += c.string() + "\n";
        if (n > bestCount) { bestCount = n; best = c; }
    }
    if (outLog) *outLog = log;
    if (!best.empty()) return best;
    // fallback to first existing candidate, else first candidate
    for (const auto& c : candidates) { std::error_code ec; if (std::filesystem::exists(c, ec)) return c; }
    return candidates.empty() ? std::filesystem::path() : candidates.front();
}

// Back-compat wrapper.
inline std::filesystem::path presetDir() { return findPresetDir(nullptr); }

}  // namespace AppPaths
