#pragma once
#include "tabs/TabData.h"
#include <string>
#include <vector>
#include <functional>
#include <atomic>
#include <thread>
#include <mutex>

struct SongsterrResult {
    bool ok = false;
    std::string error;
    std::string songTitle;
    std::vector<TabTrack> tracks;
};

class SongsterrImporter {
public:
    SongsterrImporter() = default;
    ~SongsterrImporter();

    // Starts async fetch+parse. Poll isReady().
    void beginImport(const std::string& url);
    bool isBusy() const { return busy_.load(); }
    bool isReady() const { return ready_.load(); }
    SongsterrResult takeResult();

    // Pure helpers (testable)
    static int ExtractSongId(const std::string& url);
    static SongsterrResult ParseSongJson(const std::string& jsonText, const std::string& sourceHint = {});

private:
    static std::string HttpGet(const std::wstring& host, const std::wstring& path, bool https, std::string& err);
    void worker(std::string url);

    std::atomic<bool> busy_{false};
    std::atomic<bool> ready_{false};
    std::mutex m_;
    SongsterrResult result_;
    std::thread th_;
};
