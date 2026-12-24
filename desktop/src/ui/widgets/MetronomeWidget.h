#pragma once
#include <vector>
struct WidgetState;
class AudioEngine;

struct MetronomeWidgetState {
    bool enabled = false;
    float bpm = 120.0f;
    int beatsPerBar = 4;
    int beatUnit = 4; // 4 or 8
    float volume = 0.35f;
    std::vector<double> tapTimes;
    int lastBeat = 0;
    double lastFlash = 0.0;
};

void RenderMetronomeWidget(WidgetState& w, float width, AudioEngine* engine, MetronomeWidgetState& st);
