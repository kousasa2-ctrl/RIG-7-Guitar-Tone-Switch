#pragma once
#include "tabs/TabData.h"
#include <string>
#include <vector>

enum class ExerciseType {
    Spider124 = 0,
    AmPentatonic,
    CMajorScale,
    ArpeggioAmFCG,
    RockRiffPower,
    BendVibrato,
    GeneratedScale,
};

struct ExerciseParams {
    int tonicMidi = 45;   // A2 default (Am)
    int rootFret = 5;     // position
    int tempoBpm = 90;
    std::string scaleName = "Natural Minor";
};

class ExerciseGenerator {
public:
    static std::vector<std::string> builtinNames();
    static TabTrack buildBuiltin(int index, const ExerciseParams& p);

    // Generator: creates a scale exercise in given position.
    static TabTrack generateScale(const ExerciseParams& p);
    static TabTrack generateWeakSpots(const std::vector<std::pair<int,int>>& weakFrets, int numStrings, const std::vector<int>& tuningMidi);

    static int tonicFromName(const std::string& name); // returns midi octave base (C=0..B=11)
    static const char* const* tonicNames();
    static int tonicCount();
};
