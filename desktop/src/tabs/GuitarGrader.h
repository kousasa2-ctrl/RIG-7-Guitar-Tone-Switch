#pragma once
#include "tabs/TabData.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct NoteEvent {
    int midiNote = -1;
    float centsOffset = 0.0f;
    float rms = 0.0f;
    double timestampMs = 0.0;
    bool isOnset = false;
};

enum class HitVerdict {
    None,
    Perfect,
    Good,
    Early,
    Late,
    Miss
};

struct GraderConfig {
    double perfectWindowMs = 35.0;
    double goodWindowMs = 80.0;
    double missWindowMs = 160.0;
};

struct GraderResult {
    HitVerdict verdict = HitVerdict::None;
    double timingErrorMs = 0.0; // negative = early, positive = late
    int matchedNoteIndex = -1;
    std::string advice;
};

struct HeatmapEntry {
    int stringIdx = 0;
    int fret = 0;
    int misses = 0;
    int hits = 0;
};

class GuitarGrader {
public:
    void reset();
    void setConfig(const GraderConfig& c) { cfg_ = c; }
    const GraderConfig& config() const { return cfg_; }

    // Grade a detected hit against the target note at/around playhead.
    GraderResult gradeHit(const TabTrack& track, int noteIndex, double detectedTimeSec, double noteTimeSec);

    // Mark a note as missed (when playhead passed it without a hit).
    void markMiss(int stringIdx, int fret);

    // Record a successful hit for heatmap/stats.
    void markHit(int stringIdx, int fret);

    // Dynamic tempo logic: returns recommended tempo percent (50..100).
    float updateDynamicTempo(float currentTempoPercent, bool phraseHadMistake, bool phraseClean);

    int consecutiveMistakes() const { return consecutiveMistakes_; }
    int consecutiveCleanPasses() const { return consecutiveCleanPasses_; }

    const std::vector<HeatmapEntry>& heatmap() const { return heatmap_; }
    std::vector<HeatmapEntry> weakest(int n) const;

    bool saveHeatmap(const std::string& path) const;
    bool loadHeatmap(const std::string& path);

    static HitVerdict verdictForErrorMs(double absErrorMs, double signedErrorMs, double perfectMs, double goodMs);

private:
    HeatmapEntry* findOrCreate(int stringIdx, int fret);

    GraderConfig cfg_;
    int consecutiveMistakes_ = 0;
    int consecutiveCleanPasses_ = 0;
    std::vector<HeatmapEntry> heatmap_;
};

const char* HitVerdictName(HitVerdict v);
