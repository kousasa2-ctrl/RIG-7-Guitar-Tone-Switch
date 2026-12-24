#pragma once
#include <vector>
#include <cstddef>
struct WidgetState;
class AudioEngine;

struct VizState {
    std::vector<float> samples; // mono snapshot
    float peaks[24]{};
    float peakHold[24]{};
    float rms = 0.0f;
    float attack = 0.0f;
};

void RenderAudioVisualizerWidget(WidgetState& w, float width, AudioEngine* engine, VizState& st);
