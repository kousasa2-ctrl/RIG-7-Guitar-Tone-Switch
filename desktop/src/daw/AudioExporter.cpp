#include "daw/AudioExporter.h"
#include "daw/MiniDawEngine.h"
#include "core/Logger.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

static bool writeWav24(const std::string& path, const std::vector<float>& interleavedStereo, uint32_t sr) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint16_t ch = 2;
    const uint16_t bps = 24;
    const uint32_t bytesPerSample = 3;
    const uint32_t dataSize = (uint32_t)(interleavedStereo.size() * bytesPerSample);
    const uint32_t byteRate = sr * ch * bytesPerSample;
    const uint16_t blockAlign = ch * (uint16_t)bytesPerSample;
    const uint32_t chunkSize = 36 + dataSize;
    f.write("RIFF",4); f.write((char*)&chunkSize,4); f.write("WAVE",4);
    f.write("fmt ",4); uint32_t fmtSize=16; f.write((char*)&fmtSize,4);
    uint16_t fmt=1; f.write((char*)&fmt,2); f.write((char*)&ch,2);
    f.write((char*)&sr,4); f.write((char*)&byteRate,4); f.write((char*)&blockAlign,2); f.write((char*)&bps,2);
    f.write("data",4); f.write((char*)&dataSize,4);
    for (float s : interleavedStereo) {
        float v = std::clamp(s, -1.0f, 1.0f);
        int32_t iv = (int32_t)std::lround(v * 8388607.0f);
        unsigned char b[3];
        b[0] = (unsigned char)(iv & 0xFF);
        b[1] = (unsigned char)((iv >> 8) & 0xFF);
        b[2] = (unsigned char)((iv >> 16) & 0xFF);
        f.write((char*)b, 3);
    }
    return true;
}

static double calcEndSec(const TimelineSnapshot& snap) {
    double endSec = 0.0;
    for (auto& c : snap.clips) endSec = std::max(endSec, c.timelineStartSec + c.durationSec);
    return endSec;
}

bool AudioExporter::RenderOfflineMixToWav(const TimelineSnapshot& snap, const std::string& wavPath, ExportScope scope, bool normalize, std::string& err) {
    TimelineSnapshot tmp = snap;
    // filter by scope
    if (scope != ExportScope::FullMix) {
        TrackRole keep = TrackRole::Backing;
        if (scope == ExportScope::BackingOnly) keep = TrackRole::Backing;
        if (scope == ExportScope::VocalOnly) keep = TrackRole::Vocal;
        if (scope == ExportScope::GuitarOnly) keep = TrackRole::Guitar;
        tmp.clips.erase(std::remove_if(tmp.clips.begin(), tmp.clips.end(), [&](auto& c){ return c.track != keep; }), tmp.clips.end());
    }
    const double endSec = calcEndSec(tmp);
    const uint32_t sr = (uint32_t)std::max(1000.0, snap.sampleRate);
    const size_t frames = (size_t)std::ceil(std::max(0.0, endSec) * sr);
    if (frames == 0) { err = "Нечего рендерить (таймлайн пуст)"; return false; }
    std::vector<float> mix(frames * 2, 0.0f);
    // render in chunks
    const int chunk = 512;
    for (size_t pos=0; pos<frames; pos += chunk) {
        const int n = (int)std::min<size_t>(chunk, frames - pos);
        MiniDawEngine::MixSnapshot(tmp, (double)pos / (double)sr, mix.data() + pos*2, n, (double)sr, false);
    }
    if (normalize) {
        float peak = 0.0f;
        for (float v : mix) peak = std::max(peak, std::fabs(v));
        if (peak > 0.0001f) {
            const float g = 0.98f / peak;
            for (float& v : mix) v = std::clamp(v * g, -1.0f, 1.0f);
        }
    } else {
        for (float& v : mix) v = std::clamp(v, -1.0f, 1.0f);
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(wavPath).parent_path(), ec);
    if (!writeWav24(wavPath, mix, sr)) { err = "Не удалось записать WAV"; return false; }
    return true;
}

static bool runFfmpeg(const std::string& ffmpeg, const std::string& args, std::string& err) {
#ifdef _WIN32
    std::string cmd = "\"" + ffmpeg + "\" " + args;
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        err = "Не удалось запустить ffmpeg.exe";
        return false;
    }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code != 0) { err = "ffmpeg завершился с ошибкой"; return false; }
    return true;
#else
    (void)ffmpeg; (void)args; err = "ffmpeg не поддержан"; return false;
#endif
}

bool AudioExporter::Export(const TimelineSnapshot& snap, const ExportOptions& opt, const std::string& ffmpegPath, std::string& finalPath, std::string& warning, std::string& err) {
    const bool hasFfmpeg = !ffmpegPath.empty() && std::filesystem::exists(ffmpegPath);
    std::filesystem::path out = opt.outPath;
    std::filesystem::path tmpWav = out;
    tmpWav.replace_extension(".tmp_mix.wav");

    if (!RenderOfflineMixToWav(snap, tmpWav.string(), opt.scope, opt.normalize && (!hasFfmpeg || opt.format==ExportFormat::Wav24), err)) return false;

    if (opt.format == ExportFormat::Wav24 || !hasFfmpeg) {
        // fallback / WAV
        std::error_code ec;
        std::filesystem::copy_file(tmpWav, out.replace_extension(".wav"), std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(tmpWav, ec);
        finalPath = out.replace_extension(".wav").string();
        if (!hasFfmpeg && opt.format != ExportFormat::Wav24) warning = "ffmpeg.exe не найден (bin/ffmpeg.exe) — сохранён WAV (fallback).";
        return true;
    }

    std::string args;
    const std::string in = "\"" + tmpWav.string() + "\"";
    const std::string o = "\"" + out.string() + "\"";
    const std::string norm = opt.normalize ? " -af \"highpass=f=80,acompressor=threshold=-18dB:ratio=3:attack=10:release=100,loudnorm=I=-14:TP=-1.0:LRA=11\"" : "";
    switch (opt.format) {
        case ExportFormat::Flac: args = "-y -i " + in + norm + " -c:a flac " + o; break;
        case ExportFormat::Mp3_320k: args = "-y -i " + in + norm + " -c:a libmp3lame -b:a 320k " + o; break;
        case ExportFormat::OggOpus: args = "-y -i " + in + norm + " -c:a libopus -b:a 160k " + o; break;
        default: args = "-y -i " + in + norm + " " + o; break;
    }
    std::string ffErr;
    if (!runFfmpeg(ffmpegPath, args, ffErr)) {
        std::error_code ec;
        std::filesystem::copy_file(tmpWav, out.replace_extension(".wav"), std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(tmpWav, ec);
        finalPath = out.replace_extension(".wav").string();
        warning = "FFmpeg ошибка, сохранён WAV fallback: " + ffErr;
        return true;
    }
    std::error_code ec; std::filesystem::remove(tmpWav, ec);
    finalPath = out.string();
    return true;
}
