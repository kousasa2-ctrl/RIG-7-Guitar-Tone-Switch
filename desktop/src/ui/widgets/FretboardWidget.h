#pragma once
#include "tabs/TabData.h"
#include "tabs/InstrumentPresets.h"
#include "tabs/SongsterrImporter.h"
#include "tabs/GuitarGrader.h"
#include <string>
#include <vector>

struct WidgetState;
class AudioEngine;
struct TunerWidgetState;

struct FretboardState {
    std::vector<InstrumentProfile> profiles;
    int profileIndex = 0;
    int mode = 0; // 0=Monitor, 1=Teacher

    // live tracking
    int detectedString = -1;
    int detectedFret = -1;
    float detectedCents = 0.0f;
    float detectedHz = 0.0f;
    int detectedMidi = -1;
    float stringEnergy[8] = {0};
    float stringPhase[8] = {0};
    int lastHitString[8] = {-1,-1,-1,-1,-1,-1,-1,-1};

    // virtual guitar interaction
    int activeMouseString = -1;
    int activeMouseFret = -1;

    // songsterr / teacher
    char songUrl[256] = {};
    SongsterrImporter importer;
    std::vector<TabTrack> tracks;
    int selectedTrack = 0;
    bool hasSong = false;
    std::string songTitle;
    std::string importStatus;

    // playback/training
    bool playing = false;
    bool waitMode = false;
    double playTimeSec = 0.0;
    double lastWallTime = 0.0;
    float tempoPercent = 100.0f; // 50..100
    bool loopAB = false;
    double loopA = 0.0;
    double loopB = 8.0f;
    int nextNoteIndex = 0;

    // teacher / lessons
    bool keyboardEnabled = true;
    int selectedLesson = 0;
    int tonicIndex = 9; // A
    int rootFret = 5;
    bool autoTempo = false;
    bool autoSoundLesson = false;
    bool lessonLoaded = false;

    // grading / feedback
    GuitarGrader grader;
    HitVerdict lastVerdict = HitVerdict::None;
    std::string lastAdvice;
    double lastVerdictTime = -100.0;
    int phraseMistakes = 0;
    int phraseHits = 0;
    double phraseStartSec = 0.0;
    bool heatmapLoaded = false;
};

void RenderFretboardWidget(WidgetState& w, float width, AudioEngine* engine, FretboardState& st, const TunerWidgetState& tuner);
float FretboardWidgetDesiredHeight(const WidgetState& w, const FretboardState& st);
