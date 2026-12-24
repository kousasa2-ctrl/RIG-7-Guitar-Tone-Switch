#include "core/Logger.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace riglog {
namespace {

std::mutex g_mu;
std::wstring g_path;
std::string g_lastStage = "startup";
std::atomic<bool> g_inited{false};
constexpr std::uintmax_t kMaxBytes = 2u * 1024u * 1024u;

std::wstring defaultLogPath() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::filesystem::path p = (n > 0) ? std::filesystem::path(buf).parent_path() : std::filesystem::current_path();
    p /= L"rig_pk.log";
    return p.wstring();
}

const char* levelName(Level l) {
    switch (l) {
        case Level::Info: return "INFO";
        case Level::Warn: return "WARN";
        case Level::Error: return "ERROR";
    }
    return "INFO";
}

std::string timestamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t tt = system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &tt);
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
    return buf;
}

void rotateIfNeededLocked() {
    if (g_path.empty()) return;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(g_path, ec);
    if (!ec && sz > kMaxBytes) {
        // Truncate by reopening; avoids remove() failures on Windows.
        std::ofstream f(g_path, std::ios::trunc | std::ios::binary);
    }
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
    const unsigned long code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    const void* addr = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr;
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "CRASH ExceptionCode=0x%08lX Address=%p LastStage=%s",
                  code, addr, g_lastStage.c_str());
    // Best-effort direct write (avoid taking locks in unstable state).
    try {
        std::ofstream f(g_path.empty() ? defaultLogPath() : g_path, std::ios::app | std::ios::binary);
        if (f) { f << "[" << timestamp() << "] [ERROR] " << buf << "\n"; f.flush(); }
    } catch (...) {}
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void init(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_path = path.empty() ? defaultLogPath() : path;
    rotateIfNeededLocked();
    g_inited.store(true);
    {
        std::ofstream f(g_path, std::ios::app | std::ios::binary);
        if (f) { f << "[" << timestamp() << "] [INFO] logger initialized\n"; f.flush(); }
    }
}

void setPath(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_path = path;
}

std::wstring path() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_path.empty() ? defaultLogPath() : g_path;
}

void log(Level level, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_path.empty()) g_path = defaultLogPath();
    rotateIfNeededLocked();
    std::ofstream f(g_path, std::ios::app | std::ios::binary);
    if (!f) return;
    f << "[" << timestamp() << "] [" << levelName(level) << "] " << message << "\n";
    f.flush();
}

void info(const std::string& message) { log(Level::Info, message); }
void warn(const std::string& message) { log(Level::Warn, message); }
void error(const std::string& message) { log(Level::Error, message); }

void installCrashHandler() {
    if (g_path.empty()) init({});
    SetUnhandledExceptionFilter(&crashFilter);
    info("crash handler installed");
}

void setLastStage(const std::string& stage) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_lastStage = stage;
}

std::string lastStage() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_lastStage;
}

}  // namespace riglog
