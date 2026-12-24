#pragma once
#include <string>
#include <vector>
#include <cstdint>

struct TabNote {
    double timeSec = 0.0;
    double durationSec = 0.25;
    int stringIdx = 0;   // 0 = 1st (thinnest/highest) in our model
    int fret = 0;
    int midiPitch = 64;
    int finger = 0;      // 1..4 recommended fingering, 0 = none
    bool isBend = false;
};

struct TabTrack {
    std::string title;
    std::string instrument;
    int numStrings = 6;
    std::vector<int> tuningMidi; // from 1st string to last
    std::vector<TabNote> notes;
};
