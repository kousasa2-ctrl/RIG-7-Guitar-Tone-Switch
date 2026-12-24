#pragma once
#include "daw/MiniDawEngine.h"
#include <string>

struct WidgetState;
class AudioEngine;

struct RecorderDawState {
    MiniDawEngine engine;
    bool expanded = false;
    bool preroll = false;
    bool prerollCounting = false;
    double prerollStart = 0.0;
    double prerollSeconds = 2.0;
    int recSource = 1; // RecSource::GuitarWet
    bool loop = false;
    double loopA = 0.0;
    double loopB = 8.0;
    bool showExport = false;
    int exportScope = 0;
    int exportFormat = 0;
    bool exportNormalize = true;
    char exportPath[260] = {};
    std::string status;
    std::string lastTakePath;
    double recStartPos = 0.0;
    // oscilloscope display buffer
    std::vector<float> oscMin;
    std::vector<float> oscMax;
    // selection / tool
    int tool = 0; // 0=cursor,1=scissors
    float zoom = 80.0f; // px per second
};

void RenderRecorderDawWidget(WidgetState& w, float width, AudioEngine* engine, RecorderDawState& st);
