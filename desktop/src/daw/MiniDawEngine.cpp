#include "daw/MiniDawEngine.h"
#include "core/Logger.h"
#include <miniaudio/miniaudio.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <ctime>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

MiniDawEngine::MiniDawEngine() {
    tracks_ = {
        {TrackRole::Backing, "Минус", 1.0f, 0.0f, false, false, false},
        {TrackRole::Vocal,   "Вокал", 1.0f, 0.0f, false, false, false},
        {TrackRole::Guitar,  "Гитара",1.0f, 0.0f, false, false, true},
    };
    publishSnapshot();
}
MiniDawEngine::~MiniDawEngine() = default;

void MiniDawEngine::setSampleRate(double sr) { if (sr > 1000) sampleRate_ = sr; }

void MiniDawEngine::clear() {
    clips_.clear();
    assets_.clear();
    publishSnapshot();
}

std::vector<std::pair<float,float>> MiniDawEngine::computePeaks(const std::vector<float>& interleavedStereo, size_t framesPerPeak) {
    std::vector<std::pair<float,float>> out;
    if (framesPerPeak == 0) framesPerPeak = 256;
    const size_t frames = interleavedStereo.size() / 2;
    out.reserve(frames / framesPerPeak + 1);
    for (size_t i=0;i<frames;i+=framesPerPeak) {
        float mn = 1.0f, mx = -1.0f;
        const size_t end = (std::min)(frames, i+framesPerPeak);
        for (size_t j=i;j<end;++j) {
            const float s = 0.5f * (interleavedStereo[j*2] + interleavedStereo[j*2+1]);
            mn = (std::min)(mn, s); mx = (std::max)(mx, s);
        }
        if (mn > mx) { mn = 0; mx = 0; }
        out.emplace_back(mn,mx);
    }
    return out;
}

std::shared_ptr<const AudioBufferAsset> MiniDawEngine::decodeFile(const std::string& path, std::string& err) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, (ma_uint32)sampleRate_);
    ma_decoder dec;
    ma_result r = ma_decoder_init_file(path.c_str(), &cfg, &dec);
    if (r != MA_SUCCESS) { err = "Не удалось открыть аудиофайл"; return nullptr; }
    ma_uint64 totalFrames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec, &totalFrames) != MA_SUCCESS || totalFrames == 0) {
        // read until end
        totalFrames = 0;
    }
    std::vector<float> samples;
    if (totalFrames > 0) {
        samples.resize((size_t)totalFrames * 2);
        ma_uint64 read = 0;
        ma_decoder_read_pcm_frames(&dec, samples.data(), totalFrames, &read);
        samples.resize((size_t)read * 2);
    } else {
        float buf[4096*2];
        for (;;) {
            ma_uint64 read = 0;
            auto rr = ma_decoder_read_pcm_frames(&dec, buf, 4096, &read);
            if (read > 0) samples.insert(samples.end(), buf, buf + (size_t)read*2);
            if (rr != MA_SUCCESS || read == 0) break;
        }
    }
    ma_decoder_uninit(&dec);
    if (samples.empty()) { err = "Файл пустой или не декодирован"; return nullptr; }
    auto a = std::make_shared<AudioBufferAsset>();
    a->id = nextAssetId_++;
    a->filePath = path;
    a->interleavedSamples = std::move(samples);
    a->sampleRate = (uint32_t)sampleRate_;
    a->durationSec = (double)(a->interleavedSamples.size()/2) / sampleRate_;
    a->waveformPeaks = computePeaks(a->interleavedSamples, 256);
    return a;
}

uint32_t MiniDawEngine::addAssetFromFile(const std::string& path, std::string& err) {
    auto a = decodeFile(path, err);
    if (!a) return 0;
    assets_.push_back(a);
    publishSnapshot();
    return a->id;
}

uint32_t MiniDawEngine::addAssetFromSamples(const std::string& name, const std::vector<float>& interleavedStereo, uint32_t sr) {
    auto a = std::make_shared<AudioBufferAsset>();
    a->id = nextAssetId_++;
    a->filePath = name;
    a->interleavedSamples = interleavedStereo;
    a->sampleRate = sr;
    a->durationSec = (double)(interleavedStereo.size()/2) / (double)std::max<uint32_t>(1,sr);
    a->waveformPeaks = computePeaks(a->interleavedSamples, 256);
    assets_.push_back(a);
    publishSnapshot();
    return a->id;
}

std::shared_ptr<const AudioBufferAsset> MiniDawEngine::findAsset(uint32_t id) const {
    for (auto& a : assets_) if (a && a->id == id) return a;
    return nullptr;
}

uint32_t MiniDawEngine::addClip(TrackRole track, uint32_t assetId, double timelineStartSec, double sourceOffsetSec, double durationSec) {
    auto a = findAsset(assetId);
    if (!a) return 0;
    AudioClip c;
    c.clipId = nextClipId_++;
    c.track = track;
    c.assetId = assetId;
    c.timelineStartSec = (std::max)(0.0, timelineStartSec);
    c.sourceOffsetSec = (std::max)(0.0, sourceOffsetSec);
    const double avail = a->durationSec - c.sourceOffsetSec;
    c.durationSec = (durationSec < 0) ? (std::max)(0.0, avail) : std::clamp(durationSec, 0.0, avail);
    clips_.push_back(c);
    publishSnapshot();
    return c.clipId;
}

bool MiniDawEngine::splitClip(uint32_t clipId, double timelineSplitSec) {
    for (size_t i=0;i<clips_.size();++i) {
        auto c = clips_[i];
        if (c.clipId != clipId) continue;
        const double rel = timelineSplitSec - c.timelineStartSec;
        if (rel <= 0.01 || rel >= c.durationSec - 0.01) return false;
        AudioClip right = c;
        right.clipId = nextClipId_++;
        right.sourceOffsetSec = c.sourceOffsetSec + rel;
        right.timelineStartSec = timelineSplitSec;
        right.durationSec = c.durationSec - rel;
        clips_[i].durationSec = rel;
        clips_.push_back(right);
        publishSnapshot();
        return true;
    }
    return false;
}

bool MiniDawEngine::trimClip(uint32_t clipId, double newStartSec, double newEndSec) {
    for (auto& c : clips_) {
        if (c.clipId != clipId) continue;
        const double oldEnd = c.timelineStartSec + c.durationSec;
        newStartSec = std::clamp(newStartSec, c.timelineStartSec, oldEnd - 0.01);
        newEndSec = std::clamp(newEndSec, newStartSec + 0.01, oldEnd);
        const double deltaStart = newStartSec - c.timelineStartSec;
        c.sourceOffsetSec += deltaStart;
        c.timelineStartSec = newStartSec;
        c.durationSec = newEndSec - newStartSec;
        publishSnapshot();
        return true;
    }
    return false;
}

void MiniDawEngine::selectClip(uint32_t clipId, bool selected) {
    for (auto& c : clips_) if (c.clipId == clipId) c.selected = selected;
    publishSnapshot();
}
void MiniDawEngine::clearSelection() { for (auto& c : clips_) c.selected = false; publishSnapshot(); }

bool MiniDawEngine::deleteSelected() {
    const size_t before = clips_.size();
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(), [](auto& c){ return c.selected; }), clips_.end());
    if (clips_.size() != before) { publishSnapshot(); return true; }
    return false;
}

void MiniDawEngine::replaceBackingTrack(uint32_t assetId) {
    auto a = findAsset(assetId);
    if (!a) return;
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(), [](auto& c){ return c.track == TrackRole::Backing; }), clips_.end());
    addClip(TrackRole::Backing, assetId, 0.0, 0.0, -1.0);
    publishSnapshot();
}

uint32_t MiniDawEngine::consolidateTrack(TrackRole track, std::string& err) {
    // find track clips
    std::vector<AudioClip> tc;
    for (auto& c : clips_) if (c.track == track) tc.push_back(c);
    if (tc.empty()) { err = "Нет клипов на дорожке"; return 0; }
    std::sort(tc.begin(), tc.end(), [](auto& a, auto& b){ return a.timelineStartSec < b.timelineStartSec; });
    double endSec = 0.0;
    for (auto& c : tc) endSec = (std::max)(endSec, c.timelineStartSec + c.durationSec);
    const size_t frames = (size_t)std::ceil(endSec * sampleRate_);
    std::vector<float> mix(frames*2, 0.0f);

    for (auto& c : tc) {
        auto a = findAsset(c.assetId); if (!a) continue;
        const size_t startF = (size_t)std::llround(c.timelineStartSec * sampleRate_);
        const size_t srcOff = (size_t)std::llround(c.sourceOffsetSec * sampleRate_);
        const size_t n = (size_t)std::llround(c.durationSec * sampleRate_);
        for (size_t i=0;i<n;++i) {
            const size_t si = srcOff + i;
            const size_t di = startF + i;
            if (si >= a->interleavedSamples.size()/2 || di >= frames) continue;
            float g = std::pow(10.0f, c.gainDb/20.0f);
            // fades
            const double t = (double)i / sampleRate_;
            const double trem = c.durationSec - t;
            if (c.fadeInSec > 0.001) g *= (float)std::clamp(t/c.fadeInSec, 0.0, 1.0);
            if (c.fadeOutSec > 0.001) g *= (float)std::clamp(trem/c.fadeOutSec, 0.0, 1.0);
            mix[di*2] += a->interleavedSamples[si*2]*g;
            mix[di*2+1] += a->interleavedSamples[si*2+1]*g;
        }
    }
    std::string name = std::string("Consolidated_") + (track==TrackRole::Backing?"Backing":track==TrackRole::Vocal?"Vocal":"Guitar");
    const uint32_t assetId = addAssetFromSamples(name, mix, (uint32_t)sampleRate_);
    // remove old clips for track and add single clip
    clips_.erase(std::remove_if(clips_.begin(), clips_.end(), [&](auto& c){ return c.track == track; }), clips_.end());
    addClip(track, assetId, 0.0, 0.0, -1.0);
    publishSnapshot();
    return assetId;
}

void MiniDawEngine::publishSnapshot() {
    auto s = std::make_shared<TimelineSnapshot>();
    s->tracks = tracks_;
    s->clips = clips_;
    s->assets = assets_;
    s->sampleRate = sampleRate_;
    std::atomic_store_explicit(&snapshot_, std::shared_ptr<const TimelineSnapshot>(s), std::memory_order_release);
}

void MiniDawEngine::setPlaying(bool p) { playing_.store(p); }
void MiniDawEngine::setRecording(bool r) { recording_.store(r); }
void MiniDawEngine::setLoop(bool on, double aSec, double bSec) { loopOn_.store(on); loopA_.store(aSec); loopB_.store(bSec); }
void MiniDawEngine::setPosition(double sec) { positionSec_.store((std::max)(0.0, sec)); }
void MiniDawEngine::advancePosition(double sec) {
    double p = positionSec_.load() + sec;
    if (loopOn_.load()) {
        const double a = loopA_.load(), b = loopB_.load();
        if (b > a + 0.01 && p >= b) p = a;
    }
    positionSec_.store(p);
}

void MiniDawEngine::MixSnapshot(const TimelineSnapshot& snap, double startSec, float* outInterleavedStereo, int frames, double sr, bool skipArmedTracks) {
    if (frames <= 0) return;
    const bool anySolo = std::any_of(snap.tracks.begin(), snap.tracks.end(), [](auto& t){ return t.solo; });
    auto trackState = [&](TrackRole r)->const DawTrackState* {
        for (auto& t : snap.tracks) if (t.role == r) return &t; return nullptr; };

    for (const auto& c : snap.clips) {
        const DawTrackState* ts = trackState(c.track);
        if (!ts) continue;
        if (ts->mute) continue;
        if (anySolo && !ts->solo) continue;
        if (skipArmedTracks && ts->armed) continue;
        // find asset
        const AudioBufferAsset* a = nullptr;
        for (auto& ap : snap.assets) { if (ap && ap->id == c.assetId) { a = ap.get(); break; } }
        if (!a) continue;

        const double clipStart = c.timelineStartSec;
        const double clipEnd = c.timelineStartSec + c.durationSec;
        const double blockStart = startSec;
        const double blockEnd = startSec + (double)frames / sr;
        if (blockEnd <= clipStart || blockStart >= clipEnd) continue;

        const float gain = ts->volume * std::pow(10.0f, c.gainDb / 20.0f);
        const float pan = std::clamp(ts->pan, -1.0f, 1.0f);
        const float gL = gain * (pan <= 0 ? 1.0f : 1.0f - pan);
        const float gR = gain * (pan >= 0 ? 1.0f : 1.0f + pan);

        for (int i=0;i<frames;++i) {
            const double t = startSec + (double)i / sr;
            if (t < clipStart || t >= clipEnd) continue;
            const double local = (t - clipStart) + c.sourceOffsetSec;
            const size_t si = (size_t)std::llround(local * sr);
            if (si >= a->interleavedSamples.size()/2) continue;
            float env = 1.0f;
            const double into = t - clipStart;
            const double rem = clipEnd - t;
            if (c.fadeInSec > 0.001) env *= (float)std::clamp(into / c.fadeInSec, 0.0, 1.0);
            if (c.fadeOutSec > 0.001) env *= (float)std::clamp(rem / c.fadeOutSec, 0.0, 1.0);
            outInterleavedStereo[i*2] += a->interleavedSamples[si*2] * gL * env;
            outInterleavedStereo[i*2+1] += a->interleavedSamples[si*2+1] * gR * env;
        }
    }
}

void MiniDawEngine::RecRing::allocate(size_t frames) {
    capFrames_ = 1; while (capFrames_ < frames) capFrames_ <<= 1;
    buf_.assign(capFrames_ * 2, 0.0f);
    head_.store(0); tail_.store(0);
}
void MiniDawEngine::RecRing::clear() { head_.store(0); tail_.store(0); }
size_t MiniDawEngine::RecRing::write(const float* interleaved, size_t frames) {
    if (capFrames_ == 0) return 0;
    const size_t head = head_.load(std::memory_order_relaxed);
    const size_t tail = tail_.load(std::memory_order_acquire);
    const size_t avail = capFrames_ - (head - tail);
    const size_t n = (std::min)(frames, avail);
    for (size_t i=0;i<n;++i) {
        const size_t pos = (head + i) & (capFrames_ - 1);
        buf_[pos*2] = interleaved[i*2];
        buf_[pos*2+1] = interleaved[i*2+1];
    }
    head_.store(head + n, std::memory_order_release);
    return n;
}
size_t MiniDawEngine::RecRing::read(float* interleaved, size_t maxFrames) {
    if (capFrames_ == 0) return 0;
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t avail = head - tail;
    const size_t n = (std::min)(maxFrames, avail);
    for (size_t i=0;i<n;++i) {
        const size_t pos = (tail + i) & (capFrames_ - 1);
        interleaved[i*2] = buf_[pos*2];
        interleaved[i*2+1] = buf_[pos*2+1];
    }
    tail_.store(tail + n, std::memory_order_release);
    return n;
}
size_t MiniDawEngine::RecRing::availableRead() const {
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t tail = tail_.load(std::memory_order_relaxed);
    return head - tail;
}

void MiniDawEngine::beginRecordingCapture() {
    recRing_.allocate((size_t)sampleRate_ * 60 * 10); // 10 min
    recRing_.clear();
    recStaging_.clear();
    recStagingFrames_ = 0;
    oscRing_.clear();
}

size_t MiniDawEngine::drainRecording(float* dstInterleaved, size_t maxFrames) {
    return recRing_.read(dstInterleaved, maxFrames);
}

static bool writeWav16(const std::string& path, const std::vector<float>& interleavedStereo, uint32_t sr) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint16_t ch = 2;
    const uint16_t bps = 16;
    const uint32_t dataSize = (uint32_t)(interleavedStereo.size() * sizeof(int16_t));
    const uint32_t byteRate = sr * ch * (bps/8);
    const uint16_t blockAlign = ch * (bps/8);
    const uint32_t chunkSize = 36 + dataSize;
    f.write("RIFF",4); f.write((char*)&chunkSize,4); f.write("WAVE",4);
    f.write("fmt ",4); uint32_t fmtSize=16; f.write((char*)&fmtSize,4);
    uint16_t fmt=1; f.write((char*)&fmt,2); f.write((char*)&ch,2);
    f.write((char*)&sr,4); f.write((char*)&byteRate,4); f.write((char*)&blockAlign,2); f.write((char*)&bps,2);
    f.write("data",4); f.write((char*)&dataSize,4);
    for (float s : interleavedStereo) {
        float v = std::clamp(s, -1.0f, 1.0f);
        int16_t iv = (int16_t)std::lround(v * 32767.0f);
        f.write((char*)&iv, 2);
    }
    return true;
}

void MiniDawEngine::finalizeRecording(const std::string& outDir, std::string& outPath, std::string& err) {
    if (recStaging_.empty()) { err = "Нет записанных данных"; return; }
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    tm = *std::localtime(&tt);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "Take_%Y%m%d_%H%M%S.wav", &tm);
    outPath = (std::filesystem::path(outDir) / buf).string();
    if (!writeWav16(outPath, recStaging_, (uint32_t)sampleRate_)) { err = "Не удалось сохранить WAV"; outPath.clear(); return; }
    riglog::info("DAW saved take: " + outPath);
}
