#pragma once
#include <vector>
#include <string>
#include <cstdint>
struct WidgetState;
class AudioEngine;
class RigNetBridge;
class RigBtBridge;

struct SysMonState {
    double lastUpdate = 0.0;
    float cpuPercent = 0.0f;
    float ramUsedGb = 0.0f;
    float ramTotalGb = 0.0f;
    unsigned long long lastIdle = 0, lastKernel = 0, lastUser = 0;
    std::vector<float> dspHistory;
};

void RenderSystemMonitorWidget(WidgetState& w, float width, AudioEngine* engine,
                               RigNetBridge* net, unsigned int sampleRate, unsigned int bufferSize,
                               SysMonState& st, RigBtBridge* bt = nullptr);
