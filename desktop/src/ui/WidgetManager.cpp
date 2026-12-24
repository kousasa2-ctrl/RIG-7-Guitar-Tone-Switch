#include "ui/WidgetManager.h"
#include <imgui.h>
#include <algorithm>

static void PushWidgetTheme() {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0x24/255.f,0x26/255.f,0x2B/255.f,1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x32/255.f,0x35/255.f,0x3C/255.f,1.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0x2D/255.f,0x30/255.f,0x36/255.f,1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x2D/255.f,0x30/255.f,0x36/255.f,1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x3A/255.f,0x3E/255.f,0x46/255.f,1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 4.0f));
}
static void PopWidgetTheme() { ImGui::PopStyleVar(4); ImGui::PopStyleColor(5); }

void WidgetManager::render(float panelWidth) {
    PushWidgetTheme();

    if (ImGui::Button("+ Виджеты", ImVec2(110, 0))) ImGui::OpenPopup("##widget_picker");
    ImGui::SameLine();
    ImGui::TextDisabled("Плитки");
    if (ImGui::BeginPopup("##widget_picker")) {
        ImGui::TextUnformatted("Активные виджеты");
        ImGui::Separator();
        for (auto& e : entries_) {
            ImGui::Checkbox(e.state.title.c_str(), &e.state.visible);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Сбросить раскладку")) {
            resetToDefault();
        }
        ImGui::EndPopup();
    }

    ImGui::Separator();

    const float w = panelWidth - 16.0f;
    int dragSrc = -1;
    int dragDst = -1;

    for (int i = 0; i < (int)entries_.size(); ++i) {
        auto& e = entries_[i];
        if (!e.state.visible) continue;
        ImGui::PushID(e.state.id.c_str());

        float actualH = e.state.expanded ? 220.0f : 130.0f;
        if (e.state.id == "tapedeck") actualH = e.state.expanded ? 320.0f : 280.0f;
        if (e.state.id == "tuner") actualH = e.state.expanded ? 400.0f : 360.0f;
        if (e.state.id == "system_monitor") actualH = e.state.expanded ? 190.0f : 150.0f;
        if (e.state.id == "audio_visualizer") actualH = e.state.expanded ? 220.0f : 150.0f;
        if (e.state.id == "fretboard") actualH = e.state.expanded ? 360.0f : 240.0f;
        if (e.state.id == "metronome") actualH = e.state.expanded ? 150.0f : 120.0f;
        if (e.state.id == "recorder_daw") actualH = e.state.expanded ? 420.0f : 240.0f;
        if (e.height) actualH = e.height(e.state, w);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0x24/255.f,0x26/255.f,0x2B/255.f,1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x32/255.f,0x35/255.f,0x3C/255.f,1.0f));
        ImGui::BeginChild(("##w_"+e.state.id).c_str(), ImVec2(w, actualH), true,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        ImGui::BeginGroup();
        ImGui::Button(":::", ImVec2(28, 22));
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            ImGui::SetDragDropPayload("RIGPK_WIDGET", &i, sizeof(int));
            ImGui::TextUnformatted(e.state.title.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("RIGPK_WIDGET")) {
                dragSrc = *(const int*)payload->Data;
                dragDst = i;
            }
            ImGui::EndDragDropTarget();
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(e.state.title.c_str());

        const float btnW = 26.0f;
        const float right = ImGui::GetWindowContentRegionMax().x;
        float x = right - (btnW * 3 + 12.0f);
        ImGui::SameLine((std::max)(x, ImGui::GetCursorPosX()));
        if (ImGui::SmallButton(e.state.settingsOpen ? "[*]" : "[o]")) e.state.settingsOpen = !e.state.settingsOpen;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Настройки");
        ImGui::SameLine();
        if (ImGui::SmallButton(e.state.expanded ? "[-]" : "[+]")) e.state.expanded = !e.state.expanded;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(e.state.expanded ? "Компактный" : "Развернуть");
        ImGui::SameLine();
        if (ImGui::SmallButton("[x]")) e.state.visible = false;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Скрыть");
        ImGui::EndGroup();

        ImGui::Separator();
        if (e.draw) e.draw(e.state, w - 16.0f);
        else ImGui::TextDisabled("(нет данных)");

        ImGui::EndChild();
        ImGui::PopStyleColor(2);
        ImGui::Spacing();

        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("RIGPK_WIDGET")) {
                dragSrc = *(const int*)payload->Data;
                dragDst = i;
            }
            ImGui::EndDragDropTarget();
        }

        ImGui::PopID();
    }

    if (dragSrc >= 0 && dragDst >= 0 && dragSrc != dragDst &&
        dragSrc < (int)entries_.size() && dragDst < (int)entries_.size()) {
        auto item = entries_[(size_t)dragSrc];
        entries_.erase(entries_.begin() + dragSrc);
        if (dragDst > dragSrc) dragDst -= 1;
        entries_.insert(entries_.begin() + dragDst, item);
    }

    PopWidgetTheme();
}
