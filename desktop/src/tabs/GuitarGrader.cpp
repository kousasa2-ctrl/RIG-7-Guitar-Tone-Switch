#include "tabs/GuitarGrader.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

const char* HitVerdictName(HitVerdict v) {
    switch (v) {
        case HitVerdict::Perfect: return "PERFECT";
        case HitVerdict::Good:    return "GOOD";
        case HitVerdict::Early:   return "EARLY";
        case HitVerdict::Late:    return "LATE";
        case HitVerdict::Miss:    return "MISS";
        default: return "NONE";
    }
}

void GuitarGrader::reset() {
    consecutiveMistakes_ = 0;
    consecutiveCleanPasses_ = 0;
}

HitVerdict GuitarGrader::verdictForErrorMs(double absErrorMs, double signedErrorMs, double perfectMs, double goodMs) {
    if (absErrorMs <= perfectMs) return HitVerdict::Perfect;
    if (absErrorMs <= goodMs) return HitVerdict::Good;
    // Outside good window: classify as early/late (up to miss window, handled by caller).
    return (signedErrorMs < 0.0) ? HitVerdict::Early : HitVerdict::Late;
}

GraderResult GuitarGrader::gradeHit(const TabTrack& /*track*/, int noteIndex, double detectedTimeSec, double noteTimeSec) {
    GraderResult r;
    r.matchedNoteIndex = noteIndex;
    const double errMs = (detectedTimeSec - noteTimeSec) * 1000.0;
    r.timingErrorMs = errMs;
    const double absMs = std::fabs(errMs);
    r.verdict = verdictForErrorMs(absMs, errMs, cfg_.perfectWindowMs, cfg_.goodWindowMs);

    // Outside miss window counts as miss.
    if (absMs > cfg_.missWindowMs) {
        r.verdict = HitVerdict::Miss;
    }

    if (r.verdict == HitVerdict::Perfect) {
        r.advice = "Отлично! Чистое попадание.";
        consecutiveMistakes_ = 0;
        consecutiveCleanPasses_++;
    } else if (r.verdict == HitVerdict::Good) {
        r.advice = (errMs < 0) ? "Чуть раньше — слушай клик." : "Чуть позже — держи темп.";
        consecutiveMistakes_ = 0;
        consecutiveCleanPasses_++;
    } else if (r.verdict == HitVerdict::Early) {
        r.advice = "Спешишь — слушай клик метронома.";
        consecutiveMistakes_++;
        consecutiveCleanPasses_ = 0;
    } else if (r.verdict == HitVerdict::Late) {
        r.advice = "Отстаёшь — держи ровный темп.";
        consecutiveMistakes_++;
        consecutiveCleanPasses_ = 0;
    } else if (r.verdict == HitVerdict::Miss) {
        r.advice = "Промах — сфокусируйся на этой позиции.";
        consecutiveMistakes_++;
        consecutiveCleanPasses_ = 0;
    }
    return r;
}

HeatmapEntry* GuitarGrader::findOrCreate(int stringIdx, int fret) {
    for (auto& e : heatmap_) {
        if (e.stringIdx == stringIdx && e.fret == fret) return &e;
    }
    heatmap_.push_back(HeatmapEntry{stringIdx, fret, 0, 0});
    return &heatmap_.back();
}

void GuitarGrader::markMiss(int stringIdx, int fret) {
    auto* e = findOrCreate(stringIdx, fret);
    e->misses++;
}

void GuitarGrader::markHit(int stringIdx, int fret) {
    auto* e = findOrCreate(stringIdx, fret);
    e->hits++;
}

float GuitarGrader::updateDynamicTempo(float currentTempoPercent, bool phraseHadMistake, bool phraseClean) {
    float t = currentTempoPercent;
    if (phraseHadMistake && consecutiveMistakes_ > 2) {
        t = 70.0f; // drop to 70% on >2 consecutive mistakes
    } else if (phraseClean) {
        t = std::min(100.0f, t + 5.0f);
    }
    return std::clamp(t, 50.0f, 100.0f);
}

std::vector<HeatmapEntry> GuitarGrader::weakest(int n) const {
    std::vector<HeatmapEntry> out = heatmap_;
    std::sort(out.begin(), out.end(), [](const HeatmapEntry& a, const HeatmapEntry& b) {
        const int sa = a.misses * 2 - a.hits;
        const int sb = b.misses * 2 - b.hits;
        if (sa != sb) return sa > sb;
        return a.misses > b.misses;
    });
    if ((int)out.size() > n) out.resize((size_t)n);
    // keep only entries that actually have misses
    std::vector<HeatmapEntry> filtered;
    for (auto& e : out) if (e.misses > 0) filtered.push_back(e);
    return filtered;
}

bool GuitarGrader::saveHeatmap(const std::string& path) const {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    out << "string,fret,misses,hits\n";
    for (const auto& e : heatmap_) {
        out << e.stringIdx << "," << e.fret << "," << e.misses << "," << e.hits << "\n";
    }
    return true;
}

bool GuitarGrader::loadHeatmap(const std::string& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::vector<HeatmapEntry> loaded;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line.rfind("string", 0) == 0) continue;
        std::stringstream ss(line);
        std::string a,b,c,d;
        if (!std::getline(ss, a, ',')) continue;
        if (!std::getline(ss, b, ',')) continue;
        if (!std::getline(ss, c, ',')) continue;
        if (!std::getline(ss, d, ',')) continue;
        try {
            HeatmapEntry e;
            e.stringIdx = std::stoi(a);
            e.fret = std::stoi(b);
            e.misses = std::stoi(c);
            e.hits = std::stoi(d);
            loaded.push_back(e);
        } catch (...) { continue; }
    }
    heatmap_ = std::move(loaded);
    return true;
}
