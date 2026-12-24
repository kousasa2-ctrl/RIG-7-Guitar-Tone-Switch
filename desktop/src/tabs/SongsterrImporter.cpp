#include "tabs/SongsterrImporter.h"
#include "core/Logger.h"
#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

#include <sstream>
#include <algorithm>
#include <cctype>

using nlohmann::json;

SongsterrImporter::~SongsterrImporter() {
    if (th_.joinable()) th_.join();
}

int SongsterrImporter::ExtractSongId(const std::string& url) {
    // find last run of digits that is reasonably long
    int best = 0; int cur = 0; int curVal = 0;
    for (size_t i=0;i<=url.size();++i) {
        if (i < url.size() && std::isdigit((unsigned char)url[i])) {
            curVal = curVal * 10 + (url[i]-'0');
            cur++;
        } else {
            if (cur >= 2) best = curVal;
            cur = 0; curVal = 0;
        }
    }
    return best;
}

static std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}
static std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

std::string SongsterrImporter::HttpGet(const std::wstring& host, const std::wstring& path, bool https, std::string& err) {
#ifdef _WIN32
    HINTERNET hSession = WinHttpOpen(L"RigPK/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { err = "WinHttpOpen failed"; return {}; }
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT, 0);
    if (!hConnect) { err = "WinHttpConnect failed"; WinHttpCloseHandle(hSession); return {}; }
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), NULL, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) { err = "WinHttpOpenRequest failed"; WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return {}; }
    DWORD timeout = 10000;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
    WinHttpSetOption(hRequest, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
    BOOL ok = WinHttpSendRequest(hRequest, L"Accept: application/json\r\n", (DWORD)-1L,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(hRequest, NULL);
    if (!ok) { err = "HTTP request failed"; WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return {}; }
    std::string body;
    DWORD avail = 0;
    do {
        avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
        if (avail == 0) break;
        std::string buf; buf.resize(avail);
        DWORD read = 0;
        if (WinHttpReadData(hRequest, buf.data(), avail, &read)) body.append(buf.data(), read);
        else break;
    } while (avail > 0);
    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return body;
#else
    (void)host; (void)path; (void)https; err = "WinHTTP unavailable"; return {};
#endif
}

static std::vector<int> parseTuning(const json& t) {
    std::vector<int> out;
    if (t.is_array()) {
        for (auto& v : t) if (v.is_number_integer()) out.push_back(v.get<int>());
    }
    // Songsterr tuning is often low->high (6th->1st). Our model expects 1st->last.
    if (out.size() >= 4) {
        // heuristic: if first element is much lower than last, it's low->high
        if (out.front() < out.back()) std::reverse(out.begin(), out.end());
    }
    return out;
}

SongsterrResult SongsterrImporter::ParseSongJson(const std::string& jsonText, const std::string& sourceHint) {
    SongsterrResult r;
    try {
        auto j = json::parse(jsonText);

        // Title
        if (j.contains("title") && j["title"].is_string()) r.songTitle = j["title"].get<std::string>();
        else if (j.contains("name") && j["name"].is_string()) r.songTitle = j["name"].get<std::string>();
        else if (j.contains("song") && j["song"].is_object()) {
            auto& s = j["song"];
            if (s.contains("title") && s["title"].is_string()) r.songTitle = s["title"].get<std::string>();
        }
        if (r.songTitle.empty() && !sourceHint.empty()) r.songTitle = sourceHint;

        // Tracks can be in "tracks" or top-level array
        json tracks = json::array();
        if (j.is_array()) tracks = j;
        else if (j.contains("tracks") && j["tracks"].is_array()) tracks = j["tracks"];
        else if (j.contains("part") && j["part"].is_object() && j["part"].contains("tracks")) tracks = j["part"]["tracks"];

        for (auto& tj : tracks) {
            TabTrack tr;
            if (tj.contains("name") && tj["name"].is_string()) tr.title = tj["name"].get<std::string>();
            if (tj.contains("title") && tj["title"].is_string()) tr.title = tj["title"].get<std::string>();
            if (tj.contains("instrument") && tj["instrument"].is_string()) tr.instrument = tj["instrument"].get<std::string>();
            if (tj.contains("instrumentName") && tj["instrumentName"].is_string()) tr.instrument = tj["instrumentName"].get<std::string>();

            // tuning
            if (tj.contains("tuning")) tr.tuningMidi = parseTuning(tj["tuning"]);
            if (tj.contains("strings") && tj["strings"].is_array()) {
                // alternative shape
                std::vector<int> s; for (auto& v: tj["strings"]) if (v.is_number_integer()) s.push_back(v.get<int>());
                if (!s.empty()) { if (s.front() < s.back()) std::reverse(s.begin(), s.end()); tr.tuningMidi = s; }
            }
            if (tj.contains("numStrings") && tj["numStrings"].is_number_integer()) tr.numStrings = tj["numStrings"].get<int>();
            if (!tr.tuningMidi.empty()) tr.numStrings = (int)tr.tuningMidi.size();
            if (tr.tuningMidi.empty() && tr.numStrings > 0) {
                // fallback default E standard / bass
                if (tr.numStrings == 4) tr.tuningMidi = {43,38,33,28};
                else if (tr.numStrings == 5) tr.tuningMidi = {43,38,33,28,23};
                else if (tr.numStrings == 7) tr.tuningMidi = {64,59,55,50,45,40,35};
                else tr.tuningMidi = {64,59,55,50,45,40};
            }

            // filter to stringed instruments (guitar/bass/ukulele) if instrument info exists
            std::string instLower = tr.instrument; for (auto& c: instLower) c=(char)std::tolower((unsigned char)c);
            std::string titleLower = tr.title; for (auto& c: titleLower) c=(char)std::tolower((unsigned char)c);
            bool isString = tr.instrument.empty() || instLower.find("guitar")!=std::string::npos || instLower.find("bass")!=std::string::npos || instLower.find("ukulele")!=std::string::npos
                            || titleLower.find("guitar")!=std::string::npos || titleLower.find("bass")!=std::string::npos;
            // also keep if it has measures/notes-like structure
            if (!isString) continue;

            // Notes: Songsterr shapes vary. Try common shapes.
            // shape A: measures[].beats[].notes[]
            if (tj.contains("measures") && tj["measures"].is_array()) {
                double tsec = 0.0;
                for (auto& mj : tj["measures"]) {
                    if (!mj.contains("beats") || !mj["beats"].is_array()) continue;
                    for (auto& bj : mj["beats"]) {
                        double dur = 0.25;
                        if (bj.contains("duration") && bj["duration"].is_array() && bj["duration"].size()==2) {
                            double num = bj["duration"][0].get<double>();
                            double den = (std::max)(1.0, bj["duration"][1].get<double>());
                            dur = (num/den) * 2.0; // rough: whole=2s
                        } else if (bj.contains("durationSec") && bj["durationSec"].is_number()) {
                            dur = bj["durationSec"].get<double>();
                        }
                        if (bj.contains("notes") && bj["notes"].is_array()) {
                            for (auto& nj : bj["notes"]) {
                                if (nj.contains("rest") && nj["rest"].get<bool>()) continue;
                                TabNote n;
                                n.timeSec = tsec;
                                n.durationSec = dur;
                                if (nj.contains("string") && nj["string"].is_number_integer()) n.stringIdx = (std::max)(0, nj["string"].get<int>() - 1);
                                if (nj.contains("fret") && nj["fret"].is_number_integer()) n.fret = nj["fret"].get<int>();
                                if (nj.contains("bend") ) n.isBend = true;
                                if (n.stringIdx >= 0 && n.stringIdx < (int)tr.tuningMidi.size())
                                    n.midiPitch = tr.tuningMidi[(size_t)n.stringIdx] + n.fret;
                                tr.notes.push_back(n);
                            }
                        }
                        tsec += dur;
                    }
                }
            }
            // shape B: notes[] flat
            if (tr.notes.empty() && tj.contains("notes") && tj["notes"].is_array()) {
                for (auto& nj : tj["notes"]) {
                    TabNote n;
                    if (nj.contains("time") && nj["time"].is_number()) n.timeSec = nj["time"].get<double>();
                    if (nj.contains("timeSec") && nj["timeSec"].is_number()) n.timeSec = nj["timeSec"].get<double>();
                    if (nj.contains("duration") && nj["duration"].is_number()) n.durationSec = nj["duration"].get<double>();
                    if (nj.contains("string") && nj["string"].is_number_integer()) n.stringIdx = (std::max)(0, nj["string"].get<int>() - 1);
                    if (nj.contains("fret") && nj["fret"].is_number_integer()) n.fret = nj["fret"].get<int>();
                    if (nj.contains("midiPitch") && nj["midiPitch"].is_number_integer()) n.midiPitch = nj["midiPitch"].get<int>();
                    else if (n.stringIdx >= 0 && n.stringIdx < (int)tr.tuningMidi.size()) n.midiPitch = tr.tuningMidi[(size_t)n.stringIdx] + n.fret;
                    if (nj.contains("isBend")) n.isBend = nj["isBend"].get<bool>();
                    tr.notes.push_back(n);
                }
            }

            r.tracks.push_back(std::move(tr));
        }

        r.ok = !r.tracks.empty();
        if (!r.ok) r.error = "В JSON не найдено струнных дорожек (tracks).";
        return r;
    } catch (const std::exception& e) {
        r.ok = false;
        r.error = std::string("Ошибка парсинга JSON: ") + e.what();
        return r;
    }
}

void SongsterrImporter::beginImport(const std::string& url) {
    if (busy_.load()) return;
    if (th_.joinable()) th_.join();
    ready_.store(false);
    busy_.store(true);
    {
        std::lock_guard<std::mutex> lk(m_);
        result_ = {};
    }
    th_ = std::thread([this, url]() { worker(url); });
}

SongsterrResult SongsterrImporter::takeResult() {
    std::lock_guard<std::mutex> lk(m_);
    ready_.store(false);
    return result_;
}

void SongsterrImporter::worker(std::string url) {
    SongsterrResult r;
    const int id = ExtractSongId(url);
    if (id <= 0) {
        r.ok = false; r.error = "Не удалось извлечь ID песни из URL Songsterr.";
        riglog::error("Songsterr: bad url/id: " + url);
    } else {
        riglog::info("Songsterr: importing id=" + std::to_string(id));
        std::string err;
        // Try a few endpoints
        const std::wstring host = L"www.songsterr.com";
        std::vector<std::wstring> paths = {
            L"/api/meta/" + std::to_wstring(id) + L"/revisions",
            L"/a/ra/player/song/" + std::to_wstring(id) + L".json",
            L"/api/song/" + std::to_wstring(id)
        };
        std::string body;
        for (auto& p : paths) {
            err.clear();
            body = HttpGet(host, p, true, err);
            if (!body.empty() && body.find('{') != std::string::npos) {
                riglog::info("Songsterr: got response from " + wideToUtf8(p) + " bytes=" + std::to_string(body.size()));
                r = ParseSongJson(body, std::to_string(id));
                if (r.ok) break;
            }
        }
        if (!r.ok) {
            if (r.error.empty()) r.error = err.empty() ? "Не удалось загрузить данные Songsterr (пустой ответ)." : err;
            riglog::error("Songsterr import failed: " + r.error);
        } else {
            riglog::info("Songsterr import ok: tracks=" + std::to_string(r.tracks.size()));
        }
    }
    {
        std::lock_guard<std::mutex> lk(m_);
        result_ = std::move(r);
    }
    busy_.store(false);
    ready_.store(true);
}
