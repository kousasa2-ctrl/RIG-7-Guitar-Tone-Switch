#include "ui/widgets/MetronomeWidget.h"
#include "ui/WidgetManager.h"
#include "audio/AudioEngine.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

void RenderMetronomeWidget(WidgetState& w, float width, AudioEngine* engine, MetronomeWidgetState& st) {
    (void)w;
    if (!engine) { ImGui::TextDisabled("Нет аудио"); return; }

    // Controls
    if (ImGui::Checkbox("Вкл", &st.enabled)) engine->setMetronomeEnabled(st.enabled);
    ImGui::SameLine();
    ImGui::PushItemWidth(140.0f);
    if (ImGui::SliderFloat("BPM", &st.bpm, 40.0f, 240.0f, "%.0f")) engine->setMetronomeBpm(st.bpm);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button("Tap")) {
        const double now = ImGui::GetTime();
        st.tapTimes.push_back(now);
        if (st.tapTimes.size() > 6) st.tapTimes.erase(st.tapTimes.begin());
        if (st.tapTimes.size() >= 2) {
            double sum=0; for (size_t i=1;i<st.tapTimes.size();++i) sum += (st.tapTimes[i]-st.tapTimes[i-1]);
            const double avg = sum / (double)(st.tapTimes.size()-1);
            if (avg > 0.1) { st.bpm = std::clamp((float)(60.0/avg), 40.0f, 240.0f); engine->setMetronomeBpm(st.bpm); }
        }
    }

    // time signature
    ImGui::PushItemWidth(90.0f);
    const char* sigs[] = {"4/4","3/4","6/8"};
    int sigIdx = (st.beatsPerBar==3 && st.beatUnit==4) ? 1 : (st.beatsPerBar==6 && st.beatUnit==8) ? 2 : 0;
    if (ImGui::Combo("Размер", &sigIdx, sigs, 3)) {
        if (sigIdx==0) { st.beatsPerBar=4; st.beatUnit=4; }
        else if (sigIdx==1) { st.beatsPerBar=3; st.beatUnit=4; }
        else { st.beatsPerBar=6; st.beatUnit=8; }
    }
    ImGui::PopItemWidth();
    ImGui::SameLine();
    ImGui::PushItemWidth(120.0f);
    if (ImGui::SliderFloat("Громк.", &st.volume, 0.0f, 1.0f, "%.2f")) engine->setMetronomeVolume(st.volume);
    ImGui::PopItemWidth();

    // Visual beat indicator
    const double now = ImGui::GetTime();
    const double spb = 60.0 / (double)std::max(1.0f, st.bpm) * (st.beatUnit==8 ? 0.5 : 1.0);
    const int totalBeat = (spb > 0.001) ? (int)std::floor(now / spb) : 0;
    const int beatInBar = ((totalBeat % st.beatsPerBar) + st.beatsPerBar) % st.beatsPerBar;
    const double phase = (spb>0.001) ? std::fmod(now, spb) / spb : 1.0;
    const bool flash = st.enabled && phase < 0.12;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float dotR = 10.0f;
    const float gap = 10.0f;
    const float totalW = st.beatsPerBar * (dotR*2) + (st.beatsPerBar-1)*gap;
    float x = p.x + (std::max)(0.0f, (width - 24.0f - totalW) * 0.5f);
    for (int i=0;i<st.beatsPerBar;++i) {
        ImU32 col = IM_COL32(0x2A,0x2D,0x33,255);
        if (st.enabled && i == beatInBar && flash) col = (i==0) ? IM_COL32(0xFF,0xD1,0x66,255) : IM_COL32(0x6A,0xE3,0xFF,255);
        else if (i==0) col = IM_COL32(0x55,0x4A,0x33,255);
        dl->AddCircleFilled(ImVec2(x+dotR, p.y+dotR+2), dotR, col);
        dl->AddCircle(ImVec2(x+dotR, p.y+dotR+2), dotR, IM_COL32(90,95,105,200));
        char b[4]; std::snprintf(b,sizeof(b),"%d", i+1);
        ImVec2 ts = ImGui::CalcTextSize(b);
        dl->AddText(ImVec2(x+dotR-ts.x*0.5f, p.y+dotR+2-ts.y*0.5f), IM_COL32(20,20,20,255), b);
        x += dotR*2 + gap;
    }
    ImGui::Dummy(ImVec2(width-24.0f, dotR*2 + 10.0f));
}
