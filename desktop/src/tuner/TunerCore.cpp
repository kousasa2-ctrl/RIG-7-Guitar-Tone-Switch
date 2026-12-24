#include "tuner/TunerCore.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <cstring>

namespace rig::tuner {
namespace {
constexpr double kPi = 3.14159265358979323846;

static std::vector<TuningPreset> guitarPresets(double a4) {
    (void)a4;
    return {
        {"gtr_standard", "Standard", {{"E2",82.41,40},{"A2",110.00,45},{"D3",146.83,50},{"G3",196.00,55},{"B3",246.94,59},{"E4",329.63,64}}},
        {"gtr_drop_d",   "Drop D",   {{"D2",73.42,38},{"A2",110.00,45},{"D3",146.83,50},{"G3",196.00,55},{"B3",246.94,59},{"E4",329.63,64}}},
        {"gtr_eb",       "Eb Standard",{{"Eb2",77.78,39},{"Ab2",103.83,44},{"Db3",138.59,49},{"Gb3",185.00,54},{"Bb3",233.08,58},{"Eb4",311.13,63}}},
        {"gtr_open_g",   "Open G",   {{"D2",73.42,38},{"G2",98.00,43},{"D3",146.83,50},{"G3",196.00,55},{"B3",246.94,59},{"D4",293.66,62}}},
        {"gtr_dadgad",   "DADGAD",   {{"D2",73.42,38},{"A2",110.00,45},{"D3",146.83,50},{"G3",196.00,55},{"A3",220.00,57},{"D4",293.66,62}}}
    };
}
static std::vector<TuningPreset> bass4Presets() {
    return { {"bass4_standard","Standard",{{"E1",41.20,28},{"A1",55.00,33},{"D2",73.42,38},{"G2",98.00,43}}} };
}
static std::vector<TuningPreset> bass5Presets() {
    return { {"bass5_standard","Standard",{{"B0",30.87,23},{"E1",41.20,28},{"A1",55.00,33},{"D2",73.42,38},{"G2",98.00,43}}} };
}
static std::vector<TuningPreset> ukePresets() {
    return { {"uke_standard","Standard",{{"G4",392.00,67},{"C4",261.63,60},{"E4",329.63,64},{"A4",440.00,69}}} };
}
static double applyA4(double hzAt440, double a4) { return hzAt440 * (a4 / 440.0); }
static std::vector<TuningPreset> withA4(std::vector<TuningPreset> p, double a4) {
    for (auto& pr : p) for (auto& s : pr.strings) s.targetHz = applyA4(s.targetHz, a4);
    return p;
}
static double median5(const double* v, int n) {
    double tmp[5] = {};
    for (int i = 0; i < n && i < 5; ++i) tmp[i] = v[i];
    std::sort(tmp, tmp + n);
    return tmp[n / 2];
}
} // namespace

void TunerCore::Ring::push(const float* s, std::size_t n) noexcept {
    const std::size_t w = write.load(std::memory_order_relaxed);
    const std::size_t r = read.load(std::memory_order_acquire);
    const std::size_t freeSpace = kSize - 1 - (w - r);
    const std::size_t toWrite = (n > freeSpace) ? freeSpace : n;
    for (std::size_t i = 0; i < toWrite; ++i) {
        buf[(w + i) & (kSize - 1)] = s[i];
    }
    write.store(w + toWrite, std::memory_order_release);
}
std::size_t TunerCore::Ring::pop(float* dst, std::size_t maxN) noexcept {
    const std::size_t w = write.load(std::memory_order_acquire);
    const std::size_t r = read.load(std::memory_order_relaxed);
    const std::size_t avail = w - r;
    const std::size_t n = (maxN < avail) ? maxN : avail;
    for (std::size_t i = 0; i < n; ++i) dst[i] = buf[(r + i) & (kSize - 1)];
    read.store(r + n, std::memory_order_release);
    return n;
}
std::size_t TunerCore::Ring::available() const noexcept {
    const std::size_t w = write.load(std::memory_order_acquire);
    const std::size_t r = read.load(std::memory_order_relaxed);
    return w - r;
}

TunerCore::TunerCore() {
    analysisBuf_.assign(4096, 0.0f);
    work_.assign(4096, 0.0f);
    ensurePreset();
}

void TunerCore::pushAudioBlock(const float* samples, std::size_t numFrames, double sampleRate) noexcept {
    if (!samples || numFrames == 0) return;
    if (sampleRate > 0) sampleRate_.store(sampleRate, std::memory_order_relaxed);
    ring_.push(samples, numFrames);
}

double TunerCore::midiToHz(double midi, double a4) { return a4 * std::pow(2.0, (midi - 69.0) / 12.0); }
int TunerCore::hzToMidi(double hz, double a4) {
    if (hz <= 0.0) return -1;
    return static_cast<int>(std::lround(69.0 + 12.0 * std::log2(hz / a4)));
}
std::string TunerCore::midiToNoteName(int midi) {
    static const char* names[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    if (midi < 0) return {};
    int n = ((midi % 12) + 12) % 12;
    int oct = (midi / 12) - 1;
    return std::string(names[n]) + std::to_string(oct);
}
double TunerCore::centsBetween(double hz, double targetHz) {
    if (hz <= 0.0 || targetHz <= 0.0) return 0.0;
    return 1200.0 * std::log2(hz / targetHz);
}

std::vector<TuningPreset> TunerCore::presetsFor(InstrumentType t) const {
    const double a4 = a4_.load();
    switch (t) {
        case InstrumentType::Bass4: return withA4(bass4Presets(), a4);
        case InstrumentType::Bass5: return withA4(bass5Presets(), a4);
        case InstrumentType::Ukulele: return withA4(ukePresets(), a4);
        case InstrumentType::Chromatic: return { {"chromatic","Chromatic",{}} };
        case InstrumentType::ElectricGuitar:
        case InstrumentType::AcousticGuitar:
        case InstrumentType::Custom:
        default: return withA4(guitarPresets(a4), a4);
    }
}

void TunerCore::ensurePreset() {
    auto ps = presetsFor(static_cast<InstrumentType>(instrument_.load()));
    if (ps.empty()) { snap_.strings.clear(); presetId_.clear(); return; }
    if (presetId_.empty()) presetId_ = ps.front().id;
    bool found = false;
    for (auto& p : ps) { if (p.id == presetId_) { snap_.strings = p.strings; found = true; break; } }
    if (!found) { presetId_ = ps.front().id; snap_.strings = ps.front().strings; }
}

void TunerCore::setEnabled(bool on) { std::lock_guard<std::mutex> lk(mu_); enabled_.store(on); if (!on) { snap_.enabled = false; snap_.signalDetected = false; snap_.locked = false; } else { smoothHz_ = 0.0; lastGoodHz_ = 0.0; octaveRejectCount_ = 0; hzHistCount_ = 0; hzHistPos_ = 0; stableString_ = -1; stableCount_ = 0; } }
void TunerCore::setInstrument(InstrumentType t) { std::lock_guard<std::mutex> lk(mu_); instrument_.store(static_cast<int>(t)); presetId_.clear(); stableString_ = -1; stableCount_ = 0; smoothHz_ = 0.0; lastGoodHz_ = 0.0; hzHistCount_ = 0; hzHistPos_ = 0; ensurePreset(); }
void TunerCore::setTuningPreset(const std::string& presetId) { std::lock_guard<std::mutex> lk(mu_); presetId_ = presetId; stableString_ = -1; ensurePreset(); }
void TunerCore::setAutoMode(bool autoMode) { std::lock_guard<std::mutex> lk(mu_); autoMode_.store(autoMode); if (autoMode) manualString_.store(-1); }
void TunerCore::selectManualString(int stringIndex) { std::lock_guard<std::mutex> lk(mu_); manualString_.store(stringIndex); autoMode_.store(false); stableString_ = stringIndex; }
void TunerCore::setReferenceA4(double a4Hz) { std::lock_guard<std::mutex> lk(mu_); if (a4Hz > 300.0 && a4Hz < 500.0) { a4_.store(a4Hz); presetId_.clear(); ensurePreset(); } }
TunerSnapshot TunerCore::snapshot() const { std::lock_guard<std::mutex> lk(mu_); return snap_; }

void TunerCore::pushHistory(float cents, bool valid) {
    snap_.centsHistory[snap_.historyPos % TunerSnapshot::kHistory] = cents;
    snap_.validHistory[snap_.historyPos % TunerSnapshot::kHistory] = valid ? 1 : 0;
    snap_.historyPos = (snap_.historyPos + 1) % TunerSnapshot::kHistory;
}

void TunerCore::updateTarget(double hz) {
    const double a4 = a4_.load();
    const bool autoMode = autoMode_.load();
    const InstrumentType inst = static_cast<InstrumentType>(instrument_.load());
    ensurePreset();
    snap_.autoMode = autoMode;
    if (inst == InstrumentType::Chromatic || snap_.strings.empty()) {
        snap_.activeStringIndex = -1;
        const int midi = hzToMidi(hz, a4);
        snap_.midiNote = midi;
        snap_.noteName = midiToNoteName(midi);
        snap_.targetHz = midiToHz(midi, a4);
        snap_.cents = centsBetween(hz, snap_.targetHz);
        return;
    }
    int chosen = -1;
    if (!autoMode) {
        chosen = manualString_.load();
        if (chosen < 0 || chosen >= static_cast<int>(snap_.strings.size())) chosen = 0;
    } else {
        double bestAbs = 1e9;
        int best = 0;
        for (int i = 0; i < static_cast<int>(snap_.strings.size()); ++i) {
            const double c = std::abs(centsBetween(hz, snap_.strings[i].targetHz));
            if (c < bestAbs) { bestAbs = c; best = i; }
        }
        chosen = best;
        if (stableString_ >= 0 && stableString_ < static_cast<int>(snap_.strings.size())) {
            const double curAbs = std::abs(centsBetween(hz, snap_.strings[stableString_].targetHz));
            if (chosen != stableString_ && curAbs <= bestAbs + 18.0) {
                chosen = stableString_;
            }
        }
        if (chosen == stableString_) stableCount_++;
        else { stableString_ = chosen; stableCount_ = 1; }
    }
    snap_.activeStringIndex = chosen;
    const auto& sdef = snap_.strings[chosen];
    snap_.targetHz = sdef.targetHz;
    snap_.midiNote = sdef.midiNote;
    snap_.noteName = sdef.name;
    snap_.cents = centsBetween(hz, snap_.targetHz);
}

double TunerCore::detectPitchYin(const float* x, std::size_t n, double sr, double minHz, double maxHz, double& confOut) const {
    confOut = 0.0;
    if (!x || n < 256 || sr <= 0.0) return 0.0;
    const std::size_t maxTau = std::min<std::size_t>(n / 2, static_cast<std::size_t>(sr / std::max(20.0, minHz)));
    const std::size_t minTau = std::max<std::size_t>(2, static_cast<std::size_t>(sr / std::max(minHz, maxHz)));
    if (maxTau <= minTau + 2 || maxTau >= n) return 0.0;
    std::vector<double> d(maxTau + 1, 0.0);
    for (std::size_t tau = 1; tau <= maxTau; ++tau) {
        double sum = 0.0;
        const std::size_t limit = n - maxTau;
        for (std::size_t i = 0; i < limit; ++i) {
            const double delta = static_cast<double>(x[i]) - static_cast<double>(x[i + tau]);
            sum += delta * delta;
        }
        d[tau] = sum;
    }
    std::vector<double> cmnd(maxTau + 1, 1.0);
    double running = 0.0;
    for (std::size_t tau = 1; tau <= maxTau; ++tau) {
        running += d[tau];
        cmnd[tau] = (running > 1e-12) ? (d[tau] * static_cast<double>(tau) / running) : 1.0;
    }
    const double threshold = 0.12;
    std::size_t tauEst = 0;
    for (std::size_t tau = minTau; tau + 1 < maxTau; ++tau) {
        if (cmnd[tau] < threshold) {
            while (tau + 1 < maxTau && cmnd[tau + 1] < cmnd[tau]) ++tau;
            tauEst = tau;
            break;
        }
    }
    if (tauEst == 0) {
        double best = 1e9;
        for (std::size_t tau = minTau; tau < maxTau; ++tau) {
            if (cmnd[tau] < best) { best = cmnd[tau]; tauEst = tau; }
        }
        if (best > 0.35) return 0.0;
        confOut = 1.0 - best;
    } else {
        confOut = 1.0 - cmnd[tauEst];
    }
    double betterTau = static_cast<double>(tauEst);
    if (tauEst > 1 && tauEst + 1 <= maxTau) {
        const double s0 = cmnd[tauEst - 1];
        const double s1 = cmnd[tauEst];
        const double s2 = cmnd[tauEst + 1];
        const double denom = (2.0 * s1 - s2 - s0);
        if (std::abs(denom) > 1e-12) {
            betterTau = static_cast<double>(tauEst) + (s2 - s0) / (2.0 * denom);
        }
    }
    if (betterTau <= 0.0) return 0.0;
    const double hz = sr / betterTau;
    if (hz < minHz || hz > maxHz) return 0.0;
    confOut = std::clamp(confOut, 0.0, 1.0);
    return hz;
}

void TunerCore::processPending() {
    std::lock_guard<std::mutex> lk(mu_);
    const bool en = enabled_.load();
    snap_.enabled = en;
    if (!en) { snap_.signalDetected = false; snap_.locked = false; return; }

    static thread_local std::vector<float> tmp;
    tmp.resize(4096);
    std::size_t got = 1;
    while (got > 0) {
        got = ring_.pop(tmp.data(), tmp.size());
        if (got == 0) break;
        if (analysisBuf_.size() < 4096) analysisBuf_.assign(4096, 0.0f);
        if (got >= analysisBuf_.size()) {
            std::copy(tmp.data() + (got - analysisBuf_.size()), tmp.data() + got, analysisBuf_.begin());
        } else {
            std::memmove(analysisBuf_.data(), analysisBuf_.data() + got, (analysisBuf_.size() - got) * sizeof(float));
            std::copy(tmp.data(), tmp.data() + got, analysisBuf_.end() - got);
        }
    }

    const std::size_t n = analysisBuf_.size();
    if (n < 1024) return;
    const double sr = (sampleRate_.load(std::memory_order_relaxed) > 0.0) ? sampleRate_.load(std::memory_order_relaxed) : 48000.0;
    const double rc = 1.0 / (2.0 * kPi * 45.0);
    const double dt = 1.0 / sr;
    const double alpha = rc / (rc + dt);
    std::vector<float> x(n);
    double yprev = hpfY1_;
    double xprev = hpfX1_;
    double rms = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double in = analysisBuf_[i];
        const double y = alpha * (yprev + in - xprev);
        x[i] = static_cast<float>(y);
        xprev = in; yprev = y;
        rms += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    }
    hpfX1_ = xprev; hpfY1_ = yprev;
    rms = std::sqrt(rms / static_cast<double>(n));
    const double rmsDb = 20.0 * std::log10(std::max(1e-9, rms));
    snap_.rmsDb = rmsDb;
    const double gateDb = -55.0;
    if (rmsDb < gateDb) {
        snap_.signalDetected = false;
        snap_.locked = false;
        snap_.confidence = 0.0;
        pushHistory(static_cast<float>(snap_.cents), false);
        return;
    }

    double minHz = 28.0, maxHz = 1400.0;
    const InstrumentType inst = static_cast<InstrumentType>(instrument_.load());
    if (inst == InstrumentType::Bass4) { minHz = 28.0; maxHz = 450.0; }
    else if (inst == InstrumentType::Bass5) { minHz = 22.0; maxHz = 450.0; }
    else if (inst == InstrumentType::Ukulele) { minHz = 200.0; maxHz = 1200.0; }
    else if (inst == InstrumentType::ElectricGuitar || inst == InstrumentType::AcousticGuitar) { minHz = 60.0; maxHz = 1400.0; }

    double conf = 0.0;
    double hz = this->detectPitchYin(x.data(), n, sr, minHz, maxHz, conf);
    if (hz <= 0.0 || conf < 0.55) {
        double conf2 = 0.0;
        double hz2 = this->detectPitchYin(x.data(), n, sr, 22.0, 1600.0, conf2);
        // accept fallback only if it falls within instrument range (or chromatic)
        if (hz2 >= minHz && hz2 <= maxHz && conf2 >= 0.55) { hz = hz2; conf = conf2; }
    }
    if (hz <= 0.0 || conf < 0.55 || hz < minHz * 0.9 || hz > maxHz * 1.1) {
        snap_.signalDetected = false;
        snap_.locked = false;
        snap_.confidence = conf;
        pushHistory(static_cast<float>(snap_.cents), false);
        return;
    }

    if (lastGoodHz_ > 0.0) {
        const double ratio = hz / lastGoodHz_;
        const bool octaveUp = ratio > 1.85 && ratio < 2.15;
        const bool octaveDown = ratio > 0.46 && ratio < 0.54;
        if ((octaveUp || octaveDown) && octaveRejectCount_ < 6 && conf < 0.90) {
            octaveRejectCount_++;
            hz = lastGoodHz_;
            conf *= 0.8;
        } else {
            octaveRejectCount_ = 0;
        }
    }

    if (hzHistCount_ < 5) { hzHistBuf_[hzHistCount_++] = hz; }
    else { hzHistBuf_[hzHistPos_] = hz; hzHistPos_ = (hzHistPos_ + 1) % 5; }
    double med = median5(hzHistBuf_, hzHistCount_);
    if (med > 0.0) hz = med;
    if (smoothHz_ <= 0.0) smoothHz_ = hz;
    smoothHz_ = smoothHz_ + 0.25 * (hz - smoothHz_);

    snap_.detectedHz = smoothHz_;
    snap_.confidence = conf;
    snap_.signalDetected = true;
    updateTarget(smoothHz_);
    snap_.cents = std::clamp(snap_.cents, -50.0, 50.0);
    snap_.locked = conf >= 0.75 && std::abs(snap_.cents) < 25.0;
    lastGoodHz_ = smoothHz_;
    lastMidi_ = snap_.midiNote;
    (void)lastMidi_;
    pushHistory(static_cast<float>(snap_.cents), true);
}

} // namespace rig::tuner




