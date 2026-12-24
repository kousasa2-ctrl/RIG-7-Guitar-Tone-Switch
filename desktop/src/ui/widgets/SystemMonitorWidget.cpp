#include "ui/widgets/SystemMonitorWidget.h"
#include "ui/WidgetManager.h"
#include "audio/AudioEngine.h"
#include "net/RigNetBridge.h"
#include "net/RigBtBridge.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

static void dlAddBar(ImVec2 p, float w, float h, float v) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    v = std::clamp(v, 0.0f, 1.0f);
    dl->AddRectFilled(p, ImVec2(p.x+w,p.y+h), IM_COL32(0x16,0x18,0x1C,255), 3.0f);
    ImU32 col = v < 0.6f ? IM_COL32(0x4C,0xD9,0x7A,220) : (v < 0.85f ? IM_COL32(0xFF,0xD1,0x66,220) : IM_COL32(0xFF,0x66,0x66,220));
    dl->AddRectFilled(p, ImVec2(p.x+w*v,p.y+h), col, 3.0f);
    dl->AddRect(p, ImVec2(p.x+w,p.y+h), IM_COL32(0x32,0x35,0x3C,255), 3.0f);
}

void RenderSystemMonitorWidget(WidgetState& w, float width, AudioEngine* engine,
                               RigNetBridge* net, unsigned int sampleRate, unsigned int bufferSize,
                               SysMonState& st, RigBtBridge* bt) {
    (void)w;
    const double now = ImGui::GetTime();
    if (now - st.lastUpdate > 0.5 || st.lastUpdate == 0.0) {
        st.lastUpdate = now;
#ifdef _WIN32
        FILETIME idleFt{}, kernelFt{}, userFt{};
        if (GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
            auto toUll = [](const FILETIME& ft)->unsigned long long {
                return (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
            };
            const unsigned long long idle = toUll(idleFt);
            const unsigned long long kernel = toUll(kernelFt);
            const unsigned long long user = toUll(userFt);
            if (st.lastKernel != 0 || st.lastUser != 0) {
                const unsigned long long idleDiff = idle - st.lastIdle;
                const unsigned long long kernelDiff = kernel - st.lastKernel;
                const unsigned long long userDiff = user - st.lastUser;
                const unsigned long long total = kernelDiff + userDiff;
                if (total > 0) {
                    const float busy = 1.0f - (float)((double)idleDiff / (double)total);
                    st.cpuPercent = std::clamp(busy * 100.0f, 0.0f, 100.0f);
                }
            }
            st.lastIdle = idle; st.lastKernel = kernel; st.lastUser = user;
        }
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            st.ramTotalGb = (float)((double)ms.ullTotalPhys / (1024.0*1024.0*1024.0));
            st.ramUsedGb = (float)((double)(ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0*1024.0*1024.0));
        }
#endif
        const float dsp = engine ? engine->loadPercent().load(std::memory_order_relaxed) : 0.0f;
        st.dspHistory.push_back(dsp);
        if (st.dspHistory.size() > 60) st.dspHistory.erase(st.dspHistory.begin());
    }

    const float dsp = engine ? engine->loadPercent().load(std::memory_order_relaxed) : 0.0f;
    ImGui::Text("DSP / Аудио ЦП: %.1f%%", dsp);
    {
        ImVec2 p = ImGui::GetCursorScreenPos();
        float bw = (std::max)(60.0f, width - 40.0f);
        dlAddBar(p, bw, 10.0f, dsp / 100.0f);
        ImGui::Dummy(ImVec2(bw, 10.0f));
    }
    // history spark
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float hw = (std::max)(60.0f, width - 24.0f);
        float hh = 28.0f;
        dl->AddRectFilled(p, ImVec2(p.x+hw,p.y+hh), IM_COL32(0x16,0x18,0x1C,255), 3.0f);
        dl->AddRect(p, ImVec2(p.x+hw,p.y+hh), IM_COL32(0x32,0x35,0x3C,255), 3.0f);
        if (st.dspHistory.size() > 1) {
            for (size_t i=1;i<st.dspHistory.size();++i) {
                float x0 = p.x + (float)(i-1)/(float)(st.dspHistory.size()-1)*hw;
                float x1 = p.x + (float)i/(float)(st.dspHistory.size()-1)*hw;
                float v0 = std::clamp(st.dspHistory[i-1]/100.0f,0.0f,1.0f);
                float v1 = std::clamp(st.dspHistory[i]/100.0f,0.0f,1.0f);
                dl->AddLine(ImVec2(x0,p.y+hh-v0*(hh-2)-1), ImVec2(x1,p.y+hh-v1*(hh-2)-1), IM_COL32(0x6A,0xE3,0xFF,220), 1.5f);
            }
        }
        ImGui::Dummy(ImVec2(hw, hh));
    }

    ImGui::Text("ЦП Windows: %.1f%%", st.cpuPercent);
    ImGui::Text("ОЗУ: %.2f / %.2f ГБ", st.ramUsedGb, st.ramTotalGb);

    ImGui::Separator();
    ImGui::Text("Драйвер: %s", "WASAPI (miniaudio)");
    ImGui::Text("Частота: %u Гц   Буфер: %u", sampleRate, bufferSize);
    const float latencyMs = (sampleRate > 0) ? (1000.0f * (float)bufferSize / (float)sampleRate) : 0.0f;
    ImGui::Text("Задержка: %.2f мс", latencyMs);
    const int clients = net ? net->activeClients() : 0;
    ImGui::TextColored(clients > 0 ? ImVec4(0.4f,0.9f,0.6f,1) : ImVec4(0.6f,0.6f,0.65f,1),
                       "Rig-phone: %s (%d)", clients > 0 ? "Подключен" : "Нет подключения", clients);
    if (bt) {
        const int btClients = bt->activeClients();
        const bool btRun = bt->running();
        const char* btStatus = btClients > 0 ? "Подключен" : (btRun ? "Ожидание" : "Выключен");
        ImVec4 btCol = btClients > 0 ? ImVec4(0.4f,0.9f,0.6f,1) : (btRun ? ImVec4(0.95f,0.78f,0.25f,1) : ImVec4(0.6f,0.6f,0.65f,1));
        ImGui::TextColored(btCol, "Bluetooth: %s (%d)", btStatus, btClients);
    } else {
        ImGui::TextColored(ImVec4(0.6f,0.6f,0.65f,1), "Bluetooth: н/д");
    }
}
