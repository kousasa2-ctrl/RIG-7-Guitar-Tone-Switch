#include "tabs/ExerciseGenerator.h"
#include <algorithm>
#include <cmath>

static const char* kTonics[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

const char* const* ExerciseGenerator::tonicNames() { return kTonics; }
int ExerciseGenerator::tonicCount() { return 12; }

int ExerciseGenerator::tonicFromName(const std::string& name) {
    for (int i=0;i<12;++i) if (name == kTonics[i]) return i;
    return 9; // A
}

std::vector<std::string> ExerciseGenerator::builtinNames() {
    return {
        "Разминка «Паук» (1-2-3-4)",
        "Пентатоника Ля минор (Am, 5-я позиция)",
        "Натуральный минор / До мажор (C / Am)",
        "Арпеджио и трезвучия (Am — F — C — G)",
        "Рок-рифф с квинтами (E5 — G5 — A5)",
        "Тренировка бендов и вибрато"
    };
}

static TabNote mkNote(int stringIdx, int fret, double timeSec, double dur, int midiBase, int finger, bool bend=false) {
    TabNote n;
    n.stringIdx = stringIdx;
    n.fret = fret;
    n.timeSec = timeSec;
    n.durationSec = dur;
    n.midiPitch = midiBase + fret;
    n.finger = finger;
    n.isBend = bend;
    return n;
}

static TabTrack baseTrack(const std::string& title) {
    TabTrack t;
    t.title = title;
    t.instrument = "guitar";
    t.numStrings = 6;
    t.tuningMidi = {64,59,55,50,45,40}; // E4 B3 G3 D3 A2 E2 (1st..6th)
    return t;
}

static TabTrack makeSpider() {
    TabTrack t = baseTrack("Разминка «Паук» (1-2-3-4)");
    double time = 0.0;
    const double dur = 0.25; // 16th-ish at ~120bpm feel
    // Play 1-2-3-4 on each string from 6th (index 5) to 1st (index 0), then back
    for (int pass = 0; pass < 2; ++pass) {
        const bool down = (pass == 0);
        for (int step = 0; step < 6; ++step) {
            int s = down ? (5 - step) : step; // 6th->1st then 1st->6th
            for (int f = 1; f <= 4; ++f) {
                t.notes.push_back(mkNote(s, f, time, dur, t.tuningMidi[(size_t)s], f));
                time += dur;
            }
        }
    }
    // repeat pattern up one fret (positions 5-8) for a bit of challenge
    for (int s = 5; s >= 0; --s) {
        for (int f = 5; f <= 8; ++f) {
            int finger = f - 4;
            t.notes.push_back(mkNote(s, f, time, dur, t.tuningMidi[(size_t)s], finger));
            time += dur;
        }
    }
    return t;
}

static TabTrack makeAmPentatonic() {
    TabTrack t = baseTrack("Пентатоника Ля минор (Am, 5-я позиция)");
    // Am pentatonic box 1 (5th position), strings 6->1, two notes per string
    // (stringIdx, fret, finger)
    const int pattern[][3] = {
        {5,5,1},{5,8,4},
        {4,5,1},{4,7,3},
        {3,5,1},{3,7,3},
        {2,5,1},{2,7,3},
        {1,5,1},{1,8,4},
        {0,5,1},{0,8,4},
    };
    double time = 0.0;
    const double dur = 0.28;
    // up
    for (auto &p : pattern) {
        t.notes.push_back(mkNote(p[0], p[1], time, dur, t.tuningMidi[(size_t)p[0]], p[2]));
        time += dur;
    }
    // down
    for (int i = 11; i >= 0; --i) {
        auto &p = pattern[i];
        t.notes.push_back(mkNote(p[0], p[1], time, dur, t.tuningMidi[(size_t)p[0]], p[2]));
        time += dur;
    }
    return t;
}

static TabTrack makeCMajorAmNatural() {
    TabTrack t = baseTrack("Натуральный минор / До мажор (C / Am)");
    // C major / A natural minor open-position scale across strings
    // 6th: E F G (0,1,3)  5th: A B C (0,2,3) 4th: D E F (0,2,3) 3rd: G A (0,2) 2nd: B C D (0,1,3) 1st: E F G (0,1,3)
    const int pattern[][3] = {
        {5,0,0},{5,1,1},{5,3,3},
        {4,0,0},{4,2,2},{4,3,3},
        {3,0,0},{3,2,2},{3,3,3},
        {2,0,0},{2,2,2},
        {1,0,0},{1,1,1},{1,3,3},
        {0,0,0},{0,1,1},{0,3,3},
    };
    double time = 0.0; const double dur = 0.28;
    for (auto &p : pattern) { t.notes.push_back(mkNote(p[0],p[1],time,dur,t.tuningMidi[(size_t)p[0]],p[2])); time+=dur; }
    for (int i=(int)(sizeof(pattern)/sizeof(pattern[0]))-1;i>=0;--i) { auto &p=pattern[i]; t.notes.push_back(mkNote(p[0],p[1],time,dur,t.tuningMidi[(size_t)p[0]],p[2])); time+=dur; }
    return t;
}

static TabTrack makeArpeggioAmFCG() {
    TabTrack t = baseTrack("Арпеджио и трезвучия (Am — F — C — G)");
    // Simple arpeggio patterns (string,fret,finger)
    struct Ch { const char* name; int notes[6][3]; int count; };
    // Am: A2 E3 A3 C4 E4
    const int Am[][3] = {{4,0,0},{3,2,2},{2,2,3},{1,1,1},{0,0,0},{1,1,1}};
    const int F[] [3] = {{4,3,3},{3,3,4},{2,2,2},{1,1,1},{0,1,1},{1,1,1}};
    const int Cch[][3]= {{4,3,3},{3,2,2},{2,0,0},{1,1,1},{0,0,0},{1,1,1}};
    const int G[] [3] = {{5,3,2},{4,2,1},{3,0,0},{2,0,0},{1,3,3},{0,3,4}};
    double time = 0.0; const double dur = 0.22;
    auto addChord = [&](const int notes[][3], int count){
        for (int rep=0; rep<2; ++rep) {
            for (int i=0;i<count;++i) { t.notes.push_back(mkNote(notes[i][0], notes[i][1], time, dur, t.tuningMidi[(size_t)notes[i][0]], notes[i][2])); time+=dur; }
            for (int i=count-2;i>=1;--i) { t.notes.push_back(mkNote(notes[i][0], notes[i][1], time, dur, t.tuningMidi[(size_t)notes[i][0]], notes[i][2])); time+=dur; }
        }
    };
    addChord(Am,6); addChord(F,6); addChord(Cch,6); addChord(G,6);
    return t;
}

static TabTrack makeRockRiffPower() {
    TabTrack t = baseTrack("Рок-рифф с квинтами (E5 — G5 — A5)");
    // Power chord riff: root on 6th/5th string + fifth
    double time = 0.0; const double dur = 0.28;
    auto power = [&](int rootString, int rootFret, int fingerRoot, int reps){
        for(int r=0;r<reps;++r){
            // root
            t.notes.push_back(mkNote(rootString, rootFret, time, dur, t.tuningMidi[(size_t)rootString], fingerRoot));
            // fifth (one string up, +2 frets usually; on 3rd->2nd it's +3 but we use 6th/5th strings)
            int s2 = rootString-1;
            int f2 = rootFret + 2;
            if (s2 >= 0) t.notes.push_back(mkNote(s2, f2, time, dur, t.tuningMidi[(size_t)s2], fingerRoot+2));
            // octave
            int s3 = rootString-2;
            int f3 = rootFret + 2;
            if (s3 >= 0) t.notes.push_back(mkNote(s3, f3, time, dur, t.tuningMidi[(size_t)s3], fingerRoot+3));
            time += dur * 2.0;
        }
    };
    // E5 (6th string open), G5 (6th string 3rd fret), A5 (6th string 5th fret)
    power(5, 0, 0, 4); // E5
    power(5, 3, 1, 4); // G5
    power(5, 5, 1, 4); // A5
    power(5, 3, 1, 2); // G5
    power(5, 0, 0, 2); // E5
    // end on A5 power
    power(4, 0, 0, 2); // A5 (5th string open)
    power(4, 2, 1, 2); // B5-ish
    return t;
}

static TabTrack makeBendVibrato() {
    TabTrack t = baseTrack("Тренировка бендов и вибрато");
    double time = 0.0; const double dur = 0.6;
    // Bends on 3rd string (G) and 2nd string (B) common positions
    // target: bend whole step on G string 7th fret etc.
    struct N { int s; int f; int finger; bool bend; double dur; };
    const N seq[] = {
        {2,7,3,true,0.8}, {2,7,3,false,0.5}, // bend & release feel on G string
        {2,5,1,false,0.4}, {2,7,3,true,0.8},
        {1,8,3,true,0.8}, {1,8,3,false,0.5}, // B string bend
        {1,6,1,false,0.4}, {1,8,3,true,0.8},
        {2,9,4,true,0.8}, {2,7,2,false,0.4},
        {1,10,3,true,0.8}, {1,8,1,false,0.4},
        {0,10,3,true,0.8}, {0,8,1,false,0.5},
    };
    for (auto &n : seq) {
        t.notes.push_back(mkNote(n.s, n.f, time, n.dur, t.tuningMidi[(size_t)n.s], n.finger, n.bend));
        time += n.dur + 0.1;
    }
    return t;
}

static TabTrack makeNaturalMinorOrMajor(const ExerciseParams& p) {
    // Generate natural minor / major scale starting from tonic at position.
    // We'll do a practical 3-notes-per-string pattern on 6 strings.
    TabTrack t = baseTrack("Натуральный минор / До мажор (C / Am)");
    // Use C major / A minor as the named preset but respect tonic param for generation? The lesson name is fixed.
    // For the built-in lesson keep C/Am; for generator use p.
    const int tonicPc = 0; // C
    // C major scale degrees in semitones: 0,2,4,5,7,9,11
    const int scale[] = {0,2,4,5,7,9,11};
    double time = 0.0; const double dur = 0.28;
    // build notes across fretboard in open position (0-3)
    for (int pass=0; pass<2; ++pass) {
        bool up = (pass==0);
        for (int si=0; si<6; ++si) {
            int s = up ? (5-si) : si;
            int openMidi = t.tuningMidi[(size_t)s];
            int openPc = ((openMidi % 12) + 12) % 12;
            std::vector<int> frets;
            for (int f=0; f<=5; ++f) {
                int pc = ((openPc + f) % 12 + 12) % 12;
                int rel = (pc - tonicPc + 12) % 12;
                for (int deg : scale) if (deg == rel) { frets.push_back(f); break; }
            }
            if (!up) std::reverse(frets.begin(), frets.end());
            for (int f : frets) {
                int finger = 0;
                if (f == 0) finger = 0; else if (f == 1) finger = 1; else if (f == 2) finger = 2; else if (f == 3) finger = 3; else if (f == 4) finger = 4; else finger = f;
                if (finger > 4) finger = 4;
                t.notes.push_back(mkNote(s, f, time, dur, openMidi, finger));
                time += dur;
            }
        }
    }
    return t;
}

TabTrack ExerciseGenerator::generateScale(const ExerciseParams& p) {
    TabTrack t = baseTrack("Упражнение: " + p.scaleName);
    const int tonicPc = ((p.tonicMidi % 12) + 12) % 12;
    // choose intervals
    std::vector<int> scale;
    if (p.scaleName == "Pentatonic Minor") scale = {0,3,5,7,10};
    else if (p.scaleName == "Pentatonic Major") scale = {0,2,4,7,9};
    else if (p.scaleName == "Major") scale = {0,2,4,5,7,9,11};
    else scale = {0,2,3,5,7,8,10}; // Natural Minor default

    const int root = std::clamp(p.rootFret, 1, 12);
    double time = 0.0; const double dur = 0.28;

    auto inScale = [&](int midi){ int rel = ((midi%12)+12 - tonicPc + 120) % 12; return std::find(scale.begin(),scale.end(),rel)!=scale.end(); };

    for (int pass=0; pass<2; ++pass) {
        bool up = (pass==0);
        for (int si=0; si<6; ++si) {
            int s = up ? (5-si) : si;
            int openMidi = t.tuningMidi[(size_t)s];
            std::vector<int> frets;
            for (int f = root; f <= root + 4; ++f) {
                if (f < 0) continue;
                if (inScale(openMidi + f)) frets.push_back(f);
            }
            // ensure at least 2 notes per string for playability
            if (frets.empty()) { frets.push_back(root); frets.push_back(root+3); }
            if (!up) std::reverse(frets.begin(), frets.end());
            for (int f : frets) {
                int finger = (f == 0) ? 0 : std::clamp(f - root + 1, 1, 4);
                t.notes.push_back(mkNote(s, f, time, dur, openMidi, finger));
                time += dur;
            }
        }
    }
    return t;
}

TabTrack ExerciseGenerator::generateWeakSpots(const std::vector<std::pair<int,int>>& weakFrets, int numStrings, const std::vector<int>& tuningMidi) {
    TabTrack t;
    t.title = "Разминка по слабым местам";
    t.instrument = "guitar";
    t.numStrings = std::clamp(numStrings, 4, 8);
    t.tuningMidi = tuningMidi.empty() ? std::vector<int>{64,59,55,50,45,40} : tuningMidi;
    if ((int)t.tuningMidi.size() != t.numStrings) {
        // adjust
        while ((int)t.tuningMidi.size() < t.numStrings) t.tuningMidi.push_back(t.tuningMidi.back() - 5);
        t.tuningMidi.resize((size_t)t.numStrings);
    }

    std::vector<std::pair<int,int>> spots = weakFrets;
    if (spots.empty()) {
        // default: common trouble spots
        spots = {{2,5},{1,7},{2,7},{0,5},{3,5},{4,5}};
    }
    double time = 0.0; const double dur = 0.35;
    // Build a 3-minute-ish loop by repeating
    for (int rep = 0; rep < 30; ++rep) {
        for (auto &sp : spots) {
            int s = std::clamp(sp.first, 0, t.numStrings-1);
            int f = std::clamp(sp.second, 0, 24);
            int finger = (f % 4) + 1;
            t.notes.push_back(mkNote(s, f, time, dur, t.tuningMidi[(size_t)s], finger));
            time += dur;
            // add neighbor note for context
            int f2 = std::clamp(f + ((rep%2==0)?1:-1), 0, 24);
            t.notes.push_back(mkNote(s, f2, time, dur, t.tuningMidi[(size_t)s], (finger%4)+1));
            time += dur;
        }
        if (time > 180.0) break; // ~3 min cap
    }
    return t;
}

TabTrack ExerciseGenerator::buildBuiltin(int index, const ExerciseParams& p) {
    switch (index) {
        case 0: return makeSpider();
        case 1: return makeAmPentatonic();
        case 2: return makeNaturalMinorOrMajor(p);
        case 3: return makeArpeggioAmFCG();
        case 4: return makeRockRiffPower();
        case 5: return makeBendVibrato();
        default: return generateScale(p);
    }
}
