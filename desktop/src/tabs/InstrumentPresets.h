#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>

struct InstrumentProfile {
    std::string name;
    std::string tuningName;
    int numStrings = 6;
    std::vector<int> tuningMidi; // 1st (thin/high) -> last (thick/low)
    int pitchBufferSize = 1024;
    int gmPresetNumber = 27;
    bool isBass = false;
};

inline std::vector<InstrumentProfile> BuiltinInstrumentProfiles() {
    return {
        {"Электро/Акустика 6 стр.", "Standard E", 6, {64,59,55,50,45,40}, 1024, 27, false},
        {"Электро 6 стр.", "Drop D",      6, {64,59,55,50,45,38}, 1024, 27, false},
        {"Электро 6 стр.", "Drop C",      6, {62,57,53,48,43,36}, 2048, 27, false},
        {"Электро 7 стр.", "Standard B",  7, {64,59,55,50,45,40,35}, 2048, 27, false},
        {"Электро 8 стр.", "Standard F#", 8, {64,59,55,50,45,40,35,30}, 4096, 27, false},
        {"Бас-гитара 4 стр.", "Standard E1", 4, {43,38,33,28}, 2048, 33, true},
        {"Бас-гитара 5 стр.", "Standard B0", 5, {43,38,33,28,23}, 4096, 33, true},
        {"Бас-гитара 6 стр.", "B0–C3",    6, {48,43,38,33,28,23}, 4096, 33, true},
        {"Укулеле 4 стр.", "Standard GCEA", 4, {69,64,60,67}, 1024, 24, false},
    };
}

struct FretMapping {
    int stringIdx = -1;
    int fret = -1;
    float cents = 0.0f;
};

// Map a MIDI note to nearest (string,fret) for the profile.
// Supports re-entrant tunings (ukulele high G) by checking all strings.
inline FretMapping MapMidiToFret(const InstrumentProfile& p, int midiNote, int maxFret = 24) {
    FretMapping best;
    float bestAbs = 1e9f;
    for (int s = 0; s < (int)p.tuningMidi.size(); ++s) {
        const int open = p.tuningMidi[(size_t)s];
        const int fret = midiNote - open;
        if (fret < 0 || fret > maxFret) continue;
        const float absC = std::fabs((float)(midiNote - (open + fret)) * 100.0f);
        // prefer lower fret, then thinner string
        const float score = absC + (float)fret * 0.01f + (float)s * 0.001f;
        if (score < bestAbs) {
            bestAbs = score;
            best.stringIdx = s;
            best.fret = fret;
            best.cents = 0.0f;
        }
    }
    // if not exact (micro pitch), still pick closest by pitch
    if (best.stringIdx < 0) {
        for (int s = 0; s < (int)p.tuningMidi.size(); ++s) {
            const int open = p.tuningMidi[(size_t)s];
            const int fret = std::clamp(midiNote - open, 0, maxFret);
            const float cents = (float)(midiNote - (open + fret)) * 100.0f;
            const float score = std::fabs(cents) + (float)fret * 0.01f;
            if (score < bestAbs) { bestAbs = score; best.stringIdx = s; best.fret = fret; best.cents = cents; }
        }
    }
    return best;
}

inline FretMapping MapPitchHzToFret(const InstrumentProfile& p, float freqHz, float a4 = 440.0f, int maxFret = 24) {
    if (freqHz <= 0.0f) return {};
    const float midi = 69.0f + 12.0f * std::log2(freqHz / a4);
    const int midiRound = (int)std::lround(midi);
    FretMapping best;
    float bestScore = 1e9f;
    for (int s = 0; s < (int)p.tuningMidi.size(); ++s) {
        const int open = p.tuningMidi[(size_t)s];
        const float fretF = midi - (float)open;
        const int fret = (int)std::lround(fretF);
        if (fret < 0 || fret > maxFret) continue;
        const float cents = (fretF - (float)fret) * 100.0f;
        const float score = std::fabs(cents) + (float)fret * 0.01f;
        if (score < bestScore) { bestScore = score; best.stringIdx = s; best.fret = fret; best.cents = cents; }
    }
    return best;
}
