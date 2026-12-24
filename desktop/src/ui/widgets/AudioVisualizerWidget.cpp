#include "ui/widgets/AudioVisualizerWidget.h"
#include "ui/WidgetManager.h"
#include "audio/AudioEngine.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float vizDb(float v) {
    v = std::fabs(v);
    if (v < 1e-6f) return -80.0f;
    return 20.0f * std::log10(v);
}

void RenderAudioVisualizerWidget(WidgetState& w, float width, AudioEngine* engine, VizState& st) {
    if (!engine) { ImGui::TextDisabled("Нет аудио"); return; }

    // Settings
    const int mode = w.getInt("mode", 0); // 0=wave+spec,1=spec,2=wave
    const int src  = w.getInt("source", 1); // 0=in,1=out
    if (w.settingsOpen) {
        ImGui::TextDisabled("Настройки");
        int m = mode;
        ImGui::RadioButton("Волна + Спектр", &m, 0); ImGui::SameLine();
        ImGui::RadioButton("Только спектр", &m, 1); ImGui::SameLine();
        ImGui::RadioButton("Осциллограмма", &m, 2);
        if (m != mode) w.set("mode", std::to_string(m));
        int s = src;
        ImGui::RadioButton("Вход гитары", &s, 0); ImGui::SameLine();
        ImGui::RadioButton("Выход после эффектов", &s, 1);
        if (s != src) w.set("source", std::to_string(s));
        ImGui::Separator();
    }

    engine->setVisualizerTapEnabled(true, src);

    // Drain samples
    float tmp[2048];
    const std::size_t n = engine->drainVisualizerMono(tmp, 2048);
    if (n > 0) {
        // keep last 1024 for oscilloscope
        if (st.samples.size() < 2048) st.samples.assign(2048, 0.0f);
        // append
        const std::size_t keep = 2048;
        std::vector<float> fresh(tmp, tmp + n);
        if (st.samples.size() + fresh.size() > keep) {
            const std::size_t drop = st.samples.size() + fresh.size() - keep;
            st.samples.erase(st.samples.begin(), st.samples.begin() + (std::min)(drop, st.samples.size()));
        }
        st.samples.insert(st.samples.end(), fresh.begin(), fresh.end());

        // RMS / peak for pulse
        double sum = 0.0; float peak = 0.0f;
        for (std::size_t i=0;i<n;++i){ sum += (double)tmp[i]*tmp[i]; peak = (std::max)(peak, std::fabs(tmp[i])); }
        const float rms = std::sqrt((float)(sum / (double)n));
        st.rms = st.rms * 0.85f + rms * 0.15f;
        const float targetAttack = (std::min)(1.0f, peak * 2.0f);
        if (targetAttack > st.attack) st.attack = st.attack * 0.6f + targetAttack * 0.4f;
        else st.attack *= 0.92f;

        // 24-band spectrum (simple Goertzel/DFT bins on last 1024 samples)
        const int N = 1024;
        const float* sdata = (st.samples.size() >= (size_t)N) ? (st.samples.data() + st.samples.size() - N) : st.samples.data();
        const int Nuse = (st.samples.size() >= (size_t)N) ? N : (int)st.samples.size();
        if (Nuse >= 256) {
            const double sr = engine->sampleRate();
            for (int b = 0; b < 24; ++b) {
                // log-spaced center freqs 60Hz..12kHz
                const float t = (float)b / 23.0f;
                const float freq = 60.0f * std::pow(200.0f, t); // 60..12000
                const int k = (int)std::round((double)freq * Nuse / sr);
                if (k <= 0 || k >= Nuse/2) { st.peaks[b] *= 0.90f; continue; }
                // Goertzel
                const double w = 2.0 * M_PI * k / (double)Nuse;
                const double coeff = 2.0 * std::cos(w);
                double s1=0, s2=0;
                for (int i=0;i<Nuse;++i) { double s0 = sdata[i] + coeff*s1 - s2; s2=s1; s1=s0; }
                const double power = (s1*s1 + s2*s2 - coeff*s1*s2) / (double)Nuse / (double)Nuse;
                float mag = (float)std::sqrt((std::max)(0.0, power)) * 4.0f;
                mag = std::clamp(mag, 0.0f, 1.0f);
                if (mag > st.peaks[b]) st.peaks[b] = st.peaks[b]*0.5f + mag*0.5f;
                else st.peaks[b] = st.peaks[b]*0.90f + mag*0.10f;
                if (st.peaks[b] > st.peakHold[b]) st.peakHold[b] = st.peaks[b];
                else st.peakHold[b] *= 0.985f;
            }
        }
    } else {
        // decay
        st.attack *= 0.95f;
        for (int b=0;b<24;++b) { st.peaks[b]*=0.96f; st.peakHold[b]*=0.99f; }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = w.settingsOpen ? (w.expanded ? 120.0f : 90.0f) : (w.expanded ? 150.0f : 100.0f);
    const float gap = 6.0f;

    const bool showWave = (mode == 0 || mode == 2);
    const bool showSpec = (mode == 0 || mode == 1);

    if (showWave && showSpec) {
        const float hw = (width - 24.0f - gap) * 0.5f;
        // Oscilloscope left
        {
            ImVec2 p0 = pos; ImVec2 p1 = ImVec2(pos.x + hw, pos.y + h);
            dl->AddRectFilled(p0,p1, IM_COL32(0x16,0x18,0x1C,255), 4.0f);
            dl->AddRect(p0,p1, IM_COL32(0x32,0x35,0x3C,255), 4.0f);
            const float midY = (p0.y + p1.y) * 0.5f;
            dl->AddLine(ImVec2(p0.x, midY), ImVec2(p1.x, midY), IM_COL32(60,65,75,255));
            if (st.samples.size() > 4) {
                const int Nvis = (std::min)((int)st.samples.size(), 512);
                const float* sdata = st.samples.data() + st.samples.size() - Nvis;
                for (int i=0;i<Nvis-1;++i) {
                    float x0 = p0.x + (float)i/(float)(Nvis-1)*hw;
                    float x1 = p0.x + (float)(i+1)/(float)(Nvis-1)*hw;
                    float y0 = midY - std::clamp(sdata[i], -1.0f, 1.0f) * (h*0.45f);
                    float y1 = midY - std::clamp(sdata[i+1], -1.0f, 1.0f) * (h*0.45f);
                    dl->AddLine(ImVec2(x0,y0), ImVec2(x1,y1), IM_COL32(0x4C,0xC2,0xFF,220), 1.5f);
                }
            }
            // pulse indicator
            const float pulse = std::clamp(st.attack, 0.0f, 1.0f);
            dl->AddCircleFilled(ImVec2(p1.x-10, p0.y+10), 4.0f + pulse*4.0f, IM_COL32(0xFF,0x66,0x88,(int)(80+pulse*175)), 12);
        }
        // Spectrum right
        {
            ImVec2 p0 = ImVec2(pos.x + hw + gap, pos.y);
            ImVec2 p1 = ImVec2(p0.x + hw, pos.y + h);
            dl->AddRectFilled(p0,p1, IM_COL32(0x16,0x18,0x1C,255), 4.0f);
            dl->AddRect(p0,p1, IM_COL32(0x32,0x35,0x3C,255), 4.0f);
            const float barW = (hw - 8.0f) / 24.0f;
            for (int b=0;b<24;++b) {
                const float v = std::clamp(st.peaks[b], 0.0f, 1.0f);
                const float bh = v * (h - 8.0f);
                float x0 = p0.x + 4.0f + b*barW;
                float y1 = p1.y - 4.0f;
                float y0 = y1 - bh;
                ImU32 col = IM_COL32((int)(80+v*120),(int)(180-v*40),(int)(255-v*60),220);
                dl->AddRectFilled(ImVec2(x0+1,y0), ImVec2(x0+barW-2,y1), col, 2.0f);
                // peak hold
                float ph = std::clamp(st.peakHold[b],0.0f,1.0f) * (h-8.0f);
                float py = y1 - ph;
                dl->AddLine(ImVec2(x0+1,py), ImVec2(x0+barW-2,py), IM_COL32(255,220,120,220), 2.0f);
            }
        }
        ImGui::Dummy(ImVec2(width-16.0f, h));
    } else {
        // single view
        const float hw = width - 24.0f;
        ImVec2 p0 = pos; ImVec2 p1 = ImVec2(pos.x + hw, pos.y + h);
        dl->AddRectFilled(p0,p1, IM_COL32(0x16,0x18,0x1C,255), 4.0f);
        dl->AddRect(p0,p1, IM_COL32(0x32,0x35,0x3C,255), 4.0f);
        if (showWave) {
            const float midY = (p0.y + p1.y) * 0.5f;
            dl->AddLine(ImVec2(p0.x, midY), ImVec2(p1.x, midY), IM_COL32(60,65,75,255));
            if (st.samples.size() > 4) {
                const int Nvis = (std::min)((int)st.samples.size(), 1024);
                const float* sdata = st.samples.data() + st.samples.size() - Nvis;
                for (int i=0;i<Nvis-1;++i) {
                    float x0 = p0.x + (float)i/(float)(Nvis-1)*hw;
                    float x1 = p0.x + (float)(i+1)/(float)(Nvis-1)*hw;
                    float y0 = midY - std::clamp(sdata[i], -1.0f, 1.0f) * (h*0.45f);
                    float y1 = midY - std::clamp(sdata[i+1], -1.0f, 1.0f) * (h*0.45f);
                    dl->AddLine(ImVec2(x0,y0), ImVec2(x1,y1), IM_COL32(0x4C,0xC2,0xFF,220), 1.5f);
                }
            }
        } else {
            const float barW = (hw - 8.0f) / 24.0f;
            for (int b=0;b<24;++b) {
                const float v = std::clamp(st.peaks[b], 0.0f, 1.0f);
                const float bh = v * (h - 8.0f);
                float x0 = p0.x + 4.0f + b*barW;
                float y1 = p1.y - 4.0f;
                float y0 = y1 - bh;
                ImU32 col = IM_COL32((int)(80+v*120),(int)(180-v*40),(int)(255-v*60),220);
                dl->AddRectFilled(ImVec2(x0+1,y0), ImVec2(x0+barW-2,y1), col, 2.0f);
                float ph = std::clamp(st.peakHold[b],0.0f,1.0f) * (h-8.0f);
                float py = y1 - ph;
                dl->AddLine(ImVec2(x0+1,py), ImVec2(x0+barW-2,py), IM_COL32(255,220,120,220), 2.0f);
            }
        }
        ImGui::Dummy(ImVec2(width-16.0f, h));
    }

    ImGui::TextDisabled("RMS %.1f dB  Атака %.0f%%", vizDb(st.rms), st.attack*100.0f);
}
