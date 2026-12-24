#include "ui/widgets/FretboardWidget.h"
#include "ui/WidgetManager.h"
#include "ui/widgets/TunerWidget.h"
#include "audio/AudioEngine.h"
#include "audio/PitchDetector.h"
#include "tabs/ExerciseGenerator.h"
#include "core/Logger.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

static const char* kNoteNames12[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

static std::string noteName(int midi) {
    int idx = ((midi % 12) + 12) % 12;
    int oct = midi / 12 - 1;
    char b[16]; std::snprintf(b,sizeof(b),"%s%d", kNoteNames12[idx], oct);
    return b;
}

static void ensureProfiles(FretboardState& st) {
    if (st.profiles.empty()) st.profiles = BuiltinInstrumentProfiles();
    if (st.profileIndex < 0 || st.profileIndex >= (int)st.profiles.size()) st.profileIndex = 0;
}

static const InstrumentProfile& curProfile(FretboardState& st) { ensureProfiles(st); return st.profiles[(size_t)st.profileIndex]; }

static void applyTrackToProfile(FretboardState& st, const TabTrack& tr) {
    ensureProfiles(st);
    InstrumentProfile p = st.profiles[(size_t)st.profileIndex];
    if (tr.numStrings > 0) p.numStrings = tr.numStrings;
    if (!tr.tuningMidi.empty()) { p.tuningMidi = tr.tuningMidi; p.numStrings = (int)p.tuningMidi.size(); }
    if (p.numStrings <= 4 && !p.isBass) p.pitchBufferSize = 1024;
    st.profiles.push_back(p);
    st.profiles.back().name = "Трек: " + (tr.title.empty() ? std::string("Songsterr") : tr.title);
    st.profiles.back().tuningName = "из трека";
    st.profileIndex = (int)st.profiles.size()-1;
}

static void loadBuiltinLesson(FretboardState& st, int idx) {
    ExerciseParams p;
    p.tonicMidi = 57 + st.tonicIndex; // C4-based
    p.rootFret = st.rootFret;
    p.scaleName = "Natural Minor";
    TabTrack tr = ExerciseGenerator::buildBuiltin(idx, p);
    st.tracks.clear();
    st.tracks.push_back(tr);
    st.selectedTrack = 0;
    st.hasSong = true;
    st.songTitle = tr.title;
    st.importStatus = "Урок: " + tr.title;
    st.playTimeSec = 0.0;
    st.nextNoteIndex = 0;
    st.playing = false;
    st.lessonLoaded = true;
    st.selectedLesson = idx;
    ensureProfiles(st);
    applyTrackToProfile(st, tr);
}

static std::string heatmapPath() {
    namespace fs = std::filesystem;
    const fs::path candidates[] = { fs::path("assets") / "teacher_heatmap.txt", fs::path("..") / "assets" / "teacher_heatmap.txt" };
    for (auto& c : candidates) { std::error_code ec; if (fs::exists(c.parent_path(), ec)) return c.lexically_normal().string(); }
    std::error_code ec; fs::create_directories("assets", ec);
    return (fs::path("assets") / "teacher_heatmap.txt").string();
}

static void ensureHeatmapLoaded(FretboardState& st) {
    if (st.heatmapLoaded) return;
    st.heatmapLoaded = true;
    st.grader.loadHeatmap(heatmapPath());
}

static void triggerGrade(FretboardState& st, int stringIdx, int fret, double detectedTimeSec) {
    if (!st.hasSong || st.selectedTrack < 0 || st.selectedTrack >= (int)st.tracks.size()) return;
    const auto& tr = st.tracks[(size_t)st.selectedTrack];
    if (tr.notes.empty()) return;
    int best = -1;
    double bestDt = 1e9;
    for (int i = 0; i < (int)tr.notes.size(); ++i) {
        const auto& n = tr.notes[(size_t)i];
        const double dt = std::fabs(n.timeSec - detectedTimeSec);
        if (dt < bestDt) { bestDt = dt; best = i; }
    }
    if (best < 0) return;
    const auto& note = tr.notes[(size_t)best];
    if (note.stringIdx == stringIdx && note.fret == fret) {
        GraderResult r = st.grader.gradeHit(tr, best, detectedTimeSec, note.timeSec);
        st.lastVerdict = r.verdict;
        st.lastAdvice = r.advice;
        st.lastVerdictTime = ImGui::GetTime();
        if (r.verdict == HitVerdict::Perfect || r.verdict == HitVerdict::Good) {
            st.grader.markHit(stringIdx, fret);
            st.phraseHits++;
            st.nextNoteIndex = best + 1;
            if (st.waitMode) st.playTimeSec = note.timeSec + note.durationSec;
        } else {
            st.grader.markMiss(stringIdx, fret);
            st.phraseMistakes++;
        }
    } else {
        st.grader.markMiss(note.stringIdx, note.fret);
        st.phraseMistakes++;
        st.lastVerdict = HitVerdict::Miss;
        st.lastAdvice = "Не та нота — смотри подсветку на грифе.";
        st.lastVerdictTime = ImGui::GetTime();
    }
    if (st.autoTempo) {
        if (st.grader.consecutiveMistakes() > 2) {
            st.tempoPercent = 70.0f;
            const double t = st.playTimeSec;
            st.loopA = std::max(0.0, t - 2.0);
            st.loopB = t + 2.0;
            st.loopAB = true;
            st.lastAdvice = "Темп снижен до 70% — зациклен сложный фрагмент.";
        }
    }
}

float FretboardWidgetDesiredHeight(const WidgetState& w, const FretboardState& st) {
    const bool teacher = (st.mode == 1);
    const bool expanded = w.expanded;
    float h = 40.0f;
    h += 30.0f;
    if (teacher) {
        h += 30.0f;
        h += 30.0f;
        h += 22.0f;
        h += expanded ? 255.0f : 225.0f;
    } else {
        h += expanded ? 170.0f : 132.0f;
    }
    h += 22.0f;
    return h;
}

void RenderFretboardWidget(WidgetState& w, float width, AudioEngine* engine, FretboardState& st, const TunerWidgetState& tuner) {
    ensureProfiles(st);
    ensureHeatmapLoaded(st);
    if (st.mode == 1 && !st.lessonLoaded && !st.hasSong) {
        loadBuiltinLesson(st, 0);
    }
    const InstrumentProfile& prof = curProfile(st);
    const int maxFret = (st.mode == 1 || w.expanded) ? 22 : 15;
    const float contentW = std::max(200.0f, width - 20.0f);

    {
        ImGui::PushItemWidth(170.0f);
        std::string preview = prof.name + " (" + prof.tuningName + ")";
        if (ImGui::BeginCombo("##inst", preview.c_str())) {
            for (int i = 0; i < (int)st.profiles.size(); ++i) {
                const bool sel = (i == st.profileIndex);
                std::string label = st.profiles[(size_t)i].name + " (" + st.profiles[(size_t)i].tuningName + ")";
                if (ImGui::Selectable(label.c_str(), sel)) st.profileIndex = i;
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();
        ImGui::SameLine(0.0f, 8.0f);
        auto modeButton = [&](const char* label, int modeVal) {
            const bool active = (st.mode == modeVal);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x31/255.0f,0x82/255.0f,0xCE/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x45/255.0f,0x98/255.0f,0xE2/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0x2B/255.0f,0x6C/255.0f,0xB0/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1,1,1,1));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x24/255.0f,0x26/255.0f,0x2B/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x2E/255.0f,0x31/255.0f,0x38/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0x2A/255.0f,0x2D/255.0f,0x33/255.0f,1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.82f,0.84f,0.88f,1.0f));
            }
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Border, active ? ImVec4(0x31/255.0f,0x82/255.0f,0xCE/255.0f,1.0f) : ImVec4(0x32/255.0f,0x35/255.0f,0x3C/255.0f,1.0f));
            if (ImGui::Button(label, ImVec2(74.0f, 0.0f))) st.mode = modeVal;
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
        };
        modeButton("Монитор", 0); ImGui::SameLine(0.0f, 4.0f); modeButton("Учитель", 1);
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("Глушить")) { if (engine) engine->virtualGuitarAllOff(); for (int i = 0; i < 8; ++i) st.stringEnergy[i] = 0.0f; }
        ImGui::SameLine(); ImGui::Checkbox("Клава", &st.keyboardEnabled);
    }

    const TabTrack* trk = (st.hasSong && st.selectedTrack >= 0 && st.selectedTrack < (int)st.tracks.size()) ? &st.tracks[(size_t)st.selectedTrack] : nullptr;
    if (st.mode == 1) {
        auto lessons = ExerciseGenerator::builtinNames();
        ImGui::SetNextItemWidth(220.0f);
        const char* lessonPreview = (st.selectedLesson >= 0 && st.selectedLesson < (int)lessons.size()) ? lessons[(size_t)st.selectedLesson].c_str() : "Урок";
        if (ImGui::BeginCombo("##lesson", lessonPreview)) {
            for (int i=0;i<(int)lessons.size();++i) { bool sel=(i==st.selectedLesson); if (ImGui::Selectable(lessons[(size_t)i].c_str(), sel)) { loadBuiltinLesson(st,i); st.importStatus = "Урок: " + st.songTitle; } if (sel) ImGui::SetItemDefaultFocus(); }
            ImGui::EndCombo();
        }
        ImGui::SameLine(); ImGui::SetNextItemWidth(70.0f);
        const int prevTonic = st.tonicIndex;
        ImGui::Combo("##tonic", &st.tonicIndex, ExerciseGenerator::tonicNames(), ExerciseGenerator::tonicCount());
        ImGui::SameLine(); ImGui::SetNextItemWidth(60.0f);
        const int prevRoot = st.rootFret;
        ImGui::DragInt("##pos", &st.rootFret, 0.2f, 0, 12, "Лад %d");
        ImGui::SameLine();
        if (ImGui::Button("Сгенерировать")) {
            loadBuiltinLesson(st, st.selectedLesson); // regenerate current lesson with current tonic/position
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Слабые места")) {
            auto weak = st.grader.weakest(8);
            std::vector<std::pair<int,int>> spots; for (auto& e : weak) spots.push_back({e.stringIdx, e.fret});
            TabTrack tr = ExerciseGenerator::generateWeakSpots(spots, prof.numStrings, prof.tuningMidi);
            st.tracks.clear(); st.tracks.push_back(tr); st.selectedTrack=0; st.hasSong=true; st.songTitle=tr.title;
            st.importStatus = "Урок: " + tr.title; st.playTimeSec=0; st.nextNoteIndex=0; st.lessonLoaded=true; st.loopAB=false; st.tempoPercent=80.0f;
            applyTrackToProfile(st, tr);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Сгенерировать 3-минутную разминку по вашим самым частым промахам");

        // Auto-regenerate when tonic/position changed (keeps current lesson)
        if ((prevTonic != st.tonicIndex || prevRoot != st.rootFret) && st.lessonLoaded) {
            loadBuiltinLesson(st, st.selectedLesson);
        }

        const float row2UrlW = std::max(140.0f, contentW * 0.40f);
        ImGui::PushItemWidth(row2UrlW);
        ImGui::InputTextWithHint("##songurl", "Ссылка Songsterr...", st.songUrl, sizeof(st.songUrl));
        ImGui::PopItemWidth(); ImGui::SameLine();
        if (ImGui::Button("Загрузить")) { st.importStatus = "Загрузка..."; st.importer.beginImport(st.songUrl); }

        if (st.importer.isReady()) {
            auto r = st.importer.takeResult();
            if (r.ok) {
                st.tracks = std::move(r.tracks); st.hasSong = !st.tracks.empty(); st.songTitle = r.songTitle; st.selectedTrack = 0;
                bool anyNotes = false; for (auto& tr : st.tracks) if (!tr.notes.empty()) { anyNotes = true; break; }
                if (!anyNotes) st.importStatus = "В этой дорожке Songsterr нет нот — выберите встроенное упражнение.";
                else { st.importStatus = "Загружено: " + st.songTitle + " (" + std::to_string(st.tracks.size()) + " тр.)"; if (!st.tracks.empty()) applyTrackToProfile(st, st.tracks[0]); }
                st.playTimeSec = 0.0; st.nextNoteIndex = 0;
            } else { st.importStatus = "Ошибка: " + r.error; riglog::error("Songsterr UI: " + r.error); }
        } else if (st.importer.isBusy()) { st.importStatus = "Загрузка..."; }

        ImGui::SameLine();
        if (st.hasSong && !st.tracks.empty()) {
            ImGui::SetNextItemWidth(std::max(120.0f, ImGui::GetContentRegionAvail().x));
            const int curTrack = std::clamp(st.selectedTrack, 0, (int)st.tracks.size() - 1);
            const std::string previewTrack = st.tracks[(size_t)curTrack].title.empty() ? ("Track " + std::to_string(curTrack + 1)) : st.tracks[(size_t)curTrack].title;
            if (ImGui::BeginCombo("##trk", previewTrack.c_str())) {
                for (int i = 0; i < (int)st.tracks.size(); ++i) {
                    const bool sel = (i == st.selectedTrack);
                    std::string label = st.tracks[(size_t)i].title; if (label.empty()) label = "Track " + std::to_string(i + 1);
                    label += " (" + std::to_string(st.tracks[(size_t)i].numStrings) + " стр.)";
                    if (ImGui::Selectable(label.c_str(), sel)) { st.selectedTrack = i; applyTrackToProfile(st, st.tracks[(size_t)i]); st.playTimeSec = 0.0; st.nextNoteIndex = 0; }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        if (ImGui::Button(st.playing ? "Пауза" : "Играть", ImVec2(70, 0))) { st.playing = !st.playing; st.lastWallTime = ImGui::GetTime(); }
        ImGui::SameLine(); ImGui::Checkbox("Ждать ноту", &st.waitMode);
        ImGui::SameLine(); ImGui::SetNextItemWidth(90.0f); ImGui::SliderFloat("##tempo", &st.tempoPercent, 50.0f, 100.0f, "Темп %.0f%%");
        ImGui::SameLine(); ImGui::Checkbox("Петля A-B", &st.loopAB);
        ImGui::SameLine(); ImGui::SetNextItemWidth(58.0f); float aSec = (float)st.loopA; if (ImGui::DragFloat("##la", &aSec, 0.1f, 0.0f, 9999.0f, "%.1fс")) st.loopA = aSec;
        ImGui::SameLine(); ImGui::SetNextItemWidth(58.0f); float bSec = (float)st.loopB; if (ImGui::DragFloat("##lb", &bSec, 0.1f, 0.0f, 9999.0f, "%.1fс")) st.loopB = bSec;
        if (st.loopB < st.loopA + 0.1) st.loopB = st.loopA + 0.1;
        ImGui::SameLine(); ImGui::Checkbox("Авто-темп", &st.autoTempo);
        if (!st.importStatus.empty()) ImGui::TextDisabled("%s", st.importStatus.c_str()); else ImGui::TextDisabled(" ");

    }
    trk = (st.hasSong && st.selectedTrack >= 0 && st.selectedTrack < (int)st.tracks.size()) ? &st.tracks[(size_t)st.selectedTrack] : nullptr;

    // Keyboard input (PC keys -> virtual guitar)
    if (st.keyboardEnabled && !ImGui::GetIO().WantTextInput && engine) {
        struct KeyMap { ImGuiKey key; int stringIdx; int fret; };
        const KeyMap keys[] = {
            {ImGuiKey_Z,5,0},{ImGuiKey_X,5,2},{ImGuiKey_C,5,3},{ImGuiKey_V,5,5},
            {ImGuiKey_B,4,0},{ImGuiKey_N,4,2},{ImGuiKey_M,4,3},{ImGuiKey_Comma,4,5},
            {ImGuiKey_A,3,0},{ImGuiKey_S,3,2},{ImGuiKey_D,3,4},{ImGuiKey_F,3,5},
            {ImGuiKey_G,2,0},{ImGuiKey_H,2,2},{ImGuiKey_J,2,3},{ImGuiKey_K,2,5},{ImGuiKey_L,2,7},
            {ImGuiKey_Q,1,0},{ImGuiKey_W,1,1},{ImGuiKey_E,1,3},{ImGuiKey_R,1,5},
            {ImGuiKey_T,0,0},{ImGuiKey_Y,0,1},{ImGuiKey_U,0,3},{ImGuiKey_I,0,5},{ImGuiKey_O,0,7},
        };
        const KeyMap digits[] = {
            {ImGuiKey_1,0,0},{ImGuiKey_2,1,0},{ImGuiKey_3,2,0},{ImGuiKey_4,3,0},{ImGuiKey_5,4,0},{ImGuiKey_6,5,0}
        };
        auto handleKey = [&](const KeyMap& km){
            if (km.stringIdx >= prof.numStrings) return;
            const int midi = (km.stringIdx < (int)prof.tuningMidi.size() ? prof.tuningMidi[(size_t)km.stringIdx] : 60) + km.fret;
            if (ImGui::IsKeyPressed(km.key, false)) {
                engine->virtualGuitarNoteOn(km.stringIdx, km.fret, midi, 0.85f);
                st.stringEnergy[km.stringIdx] = 1.0f;
                st.detectedString = km.stringIdx; st.detectedFret = km.fret; st.detectedMidi = midi;
                st.detectedHz = 440.0f * std::pow(2.0f, (midi - 69) / 12.0f); st.detectedCents = 0.0f;
                triggerGrade(st, km.stringIdx, km.fret, st.playTimeSec);
            }
            if (ImGui::IsKeyReleased(km.key)) {
                engine->virtualGuitarNoteOff(km.stringIdx);
            }
        };
        for (auto& km : keys) handleKey(km);
        for (auto& km : digits) handleKey(km);
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) { engine->virtualGuitarAllOff(); for (int i=0;i<8;++i) st.stringEnergy[i]=0.0f; }
    }

    // Pitch detection (shared tuner)
    {
        if (tuner.hasSignal && tuner.hz > 20.0f) {
            const float a4 = 440.0f;
            const auto m = MapPitchHzToFret(prof, tuner.hz, a4, maxFret);
            st.detectedHz = tuner.hz;
            st.detectedMidi = (tuner.noteIndex >= 0) ? (tuner.noteIndex + (tuner.octave + 1) * 12) : -1;
            st.detectedString = m.stringIdx;
            st.detectedFret = m.fret;
            st.detectedCents = m.cents;
            if (m.stringIdx >= 0 && m.stringIdx < 8) st.stringEnergy[m.stringIdx] = std::max(st.stringEnergy[m.stringIdx], 0.35f);
            if (st.mode == 1 && st.playing && std::fabs(st.detectedCents) < 35.0f && st.detectedString >= 0) {
                static double lastGradeTime = -100.0;
                const double now = ImGui::GetTime();
                if (now - lastGradeTime > 0.18) { triggerGrade(st, st.detectedString, st.detectedFret, st.playTimeSec); lastGradeTime = now; }
            }
        } else {
            for (int i = 0; i < 8; ++i) st.stringEnergy[i] *= 0.92f;
            if (st.detectedString >= 0 && st.stringEnergy[st.detectedString] < 0.02f) { st.detectedString = -1; }
        }
    }

    // Playback advance
    if (trk && st.playing) {
        const double now = ImGui::GetTime();
        if (st.lastWallTime == 0.0) st.lastWallTime = now;
        const double dt = (now - st.lastWallTime) * (double)(st.tempoPercent / 100.0f);
        st.lastWallTime = now;
        if (!st.waitMode) {
            st.playTimeSec += dt;
            if (st.loopAB && st.playTimeSec > st.loopB) {
                if (st.autoTempo) {
                    const bool hadMistake = st.phraseMistakes > 0;
                    const bool clean = (st.phraseMistakes == 0 && st.phraseHits > 0);
                    if (clean) { st.tempoPercent = std::min(100.0f, st.tempoPercent + 5.0f); st.lastAdvice = "Чистый проход! Темп +5%."; st.lastVerdict = HitVerdict::Perfect; st.lastVerdictTime = now; }
                    if (hadMistake && st.grader.consecutiveMistakes() > 2) { st.tempoPercent = 70.0f; st.lastAdvice = "Темп снижен до 70% — повторяем фрагмент."; }
                    st.phraseMistakes = 0; st.phraseHits = 0;
                }
                st.playTimeSec = st.loopA;
            }
            for (int i=0;i<(int)trk->notes.size();++i) {
                const auto& n = trk->notes[(size_t)i];
                if (n.timeSec + 0.18 < st.playTimeSec && i == st.nextNoteIndex) {
                    st.grader.markMiss(n.stringIdx, n.fret); st.phraseMistakes++; st.lastVerdict = HitVerdict::Miss;
                    st.lastAdvice = "Промах — сфокусируйся на этой позиции."; st.lastVerdictTime = now; st.nextNoteIndex = i+1;
                }
            }
        } else {
            if (st.nextNoteIndex >= 0 && st.nextNoteIndex < (int)trk->notes.size()) {
                const auto& tn = trk->notes[(size_t)st.nextNoteIndex];
                if (st.detectedString == tn.stringIdx && st.detectedFret == tn.fret && std::fabs(st.detectedCents) < 35.0f) {
                    st.nextNoteIndex++; st.playTimeSec = tn.timeSec + tn.durationSec;
                }
            } else { st.playTimeSec += dt; }
        }
        st.nextNoteIndex = 0;
        for (int i = 0; i < (int)trk->notes.size(); ++i) if (trk->notes[(size_t)i].timeSec >= st.playTimeSec - 0.05) { st.nextNoteIndex = i; break; }
    } else { st.lastWallTime = ImGui::GetTime(); }

    // Fretboard drawing
    const float infoReserve = ImGui::GetTextLineHeightWithSpacing() + 6.0f;
    const float availH = ImGui::GetContentRegionAvail().y;
    const float H = std::max(120.0f, availH - infoReserve);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float W = contentW;
    const float topH = (st.mode == 1 && trk) ? 55.0f : 0.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + W, origin.y + H), IM_COL32(0x1A, 0x1B, 0x1E, 255), 6.0f);
    dl->AddRect(origin, ImVec2(origin.x + W, origin.y + H), IM_COL32(0x32, 0x35, 0x3C, 255), 6.0f, 0, 1.0f);

    if (topH > 0.0f && trk) {
        const float ty0 = origin.y + 4.0f; const float ty1 = origin.y + topH - 2.0f;
        dl->AddRectFilled(ImVec2(origin.x + 6, ty0), ImVec2(origin.x + W - 6, ty1), IM_COL32(0x16, 0x18, 0x1C, 255), 4.0f);
        dl->AddRect(ImVec2(origin.x + 6, ty0), ImVec2(origin.x + W - 6, ty1), IM_COL32(0x32, 0x35, 0x3C, 180), 4.0f);
        const float midX = origin.x + W * 0.5f;
        dl->AddLine(ImVec2(midX, ty0 + 2), ImVec2(midX, ty1 - 2), IM_COL32(255, 220, 120, 170), 2.0f);
        const double windowSec = 4.0; const float pxPerSec = (W - 28.0f) / (float)windowSec;
        for (const auto& n : trk->notes) {
            const double dtN = n.timeSec - st.playTimeSec; if (dtN < -0.6 || dtN > windowSec) continue;
            const float x = midX + (float)dtN * pxPerSec;
            const float laneH = (ty1 - ty0 - 8.0f) / (float)std::max(1, prof.numStrings);
            const float y = ty0 + 4.0f + (float)n.stringIdx * laneH + laneH * 0.5f;
            const bool isTarget = std::fabs(dtN) < 0.12;
            const bool isHit = (st.detectedString == n.stringIdx && st.detectedFret == n.fret && isTarget);
            const ImU32 col = isHit ? IM_COL32(0x3D, 0xD6, 0x7A, 255) : (isTarget ? IM_COL32(0x6A, 0xC8, 0xFF, 255) : IM_COL32(135, 140, 150, 210));
            char fb[16]; if (n.finger > 0) std::snprintf(fb, sizeof(fb), "%d(%d)", n.fret, n.finger); else std::snprintf(fb, sizeof(fb), "%d", n.fret);
            const ImVec2 ts = ImGui::CalcTextSize(fb);
            dl->AddRectFilled(ImVec2(x - ts.x * 0.5f - 3, y - ts.y * 0.5f - 2), ImVec2(x + ts.x * 0.5f + 3, y + ts.y * 0.5f + 2), IM_COL32(0x20, 0x22, 0x28, 220), 3.0f);
            dl->AddText(ImVec2(x - ts.x * 0.5f, y - ts.y * 0.5f), col, fb);
        }
    }

    const float fbPadTop = 8.0f; const float fbPadBottom = 18.0f;
    const float fbY0 = origin.y + topH + fbPadTop; const float fbY1 = origin.y + H - fbPadBottom;
    const float fbX0 = origin.x + 34.0f; const float fbX1 = origin.x + W - 12.0f;
    const int nStr = std::clamp(prof.numStrings, 4, 8);
    auto fretX = [&](int fret) -> float { const float t = 1.0f - std::pow(2.0f, -(float)fret / 12.0f); const float tMax = 1.0f - std::pow(2.0f, -(float)maxFret / 12.0f); return fbX0 + (t / tMax) * (fbX1 - fbX0); };
    auto stringY = [&](int s) -> float { const float pad = 10.0f; return fbY0 + pad + (float)s * ((fbY1 - fbY0 - pad * 2.0f) / (float)std::max(1, nStr - 1)); };

    dl->AddRectFilled(ImVec2(fbX0, fbY0), ImVec2(fbX1, fbY1), IM_COL32(0x25, 0x21, 0x1E, 255), 4.0f);
    dl->AddRect(ImVec2(fbX0, fbY0), ImVec2(fbX1, fbY1), IM_COL32(0x32, 0x35, 0x3C, 255), 4.0f, 0, 1.0f);
    auto markerFret = [&](int f) { if (f < 1 || f > maxFret) return; const float x = (fretX(f - 1) + fretX(f)) * 0.5f; const float yMid = (fbY0 + fbY1) * 0.5f; if (f == 12 || f == 24) { dl->AddCircleFilled(ImVec2(x, yMid - 10), 4.5f, IM_COL32(220,225,230,150)); dl->AddCircleFilled(ImVec2(x, yMid + 10), 4.5f, IM_COL32(220,225,230,150)); } else { dl->AddCircleFilled(ImVec2(x, yMid), 4.5f, IM_COL32(220,225,230,130)); } };
    for (int mf : {3,5,7,9,12,15,17,19,21,24}) markerFret(mf);
    for (int f = 0; f <= maxFret; ++f) {
        const float x = fretX(f);
        if (f == 0) dl->AddRectFilled(ImVec2(x - 2.0f, fbY0), ImVec2(x + 3.0f, fbY1), IM_COL32(235,228,210,235), 1.0f);
        else dl->AddLine(ImVec2(x, fbY0), ImVec2(x, fbY1), IM_COL32(170,175,180,175), 1.5f);
        if (f > 0) { char nb[8]; std::snprintf(nb,sizeof(nb),"%d",f); const ImVec2 ts = ImGui::CalcTextSize(nb); const float nx = (fretX(f-1)+fretX(f))*0.5f - ts.x*0.5f; const bool major = (f==3||f==5||f==7||f==9||f==12||f==15||f==17||f==19||f==21||f==24); dl->AddText(ImVec2(nx, fbY1+2.0f), major?IM_COL32(190,195,205,220):IM_COL32(120,125,135,170), nb); }
    }

    int targetString = -1, targetFret = -1, targetFinger = 0;
    if (trk && st.mode == 1) {
        for (const auto& n : trk->notes) { const double dtN = n.timeSec - st.playTimeSec; if (dtN >= -0.05 && dtN <= 0.18) { targetString = n.stringIdx; targetFret = n.fret; targetFinger = n.finger; break; } }
        if (targetString < 0 && st.nextNoteIndex >= 0 && st.nextNoteIndex < (int)trk->notes.size()) { const auto& n = trk->notes[(size_t)st.nextNoteIndex]; targetString=n.stringIdx; targetFret=n.fret; targetFinger=n.finger; }
    }

    for (int s = 0; s < nStr; ++s) {
        const float y = stringY(s);
        const bool isBass = prof.isBass;
        const float thick = isBass ? (3.0f + s * 0.55f) : (1.2f + s * 0.32f);
        const ImU32 baseCol = IM_COL32(195,195,200,185);
        const int openMidi = (s < (int)prof.tuningMidi.size()) ? prof.tuningMidi[(size_t)s] : 0;
        const std::string nm = noteName(openMidi);
        dl->AddText(ImVec2(origin.x + 6.0f, y - 6.0f), IM_COL32(150,155,165,200), nm.c_str());

        float amp = st.stringEnergy[s]; if (st.activeMouseString == s) amp = std::max(amp, 0.35f);
        if (amp > 0.01f) {
            const int fret = (st.detectedString == s && st.detectedFret >= 0) ? st.detectedFret : (st.activeMouseString == s ? st.activeMouseFret : 0);
            const float xStart = fretX(std::max(0, fret)) + 3.0f; const float xEnd = fbX1; const int segs = 40; ImVec2 pts[41];
            st.stringPhase[s] += 0.35f + amp * 0.4f;
            for (int i = 0; i <= segs; ++i) { const float tt = (float)i/(float)segs; const float x = xStart + (xEnd-xStart)*tt; const float env = std::sin(tt * 3.14159265f); const float vib = std::sin(tt * 18.0f + st.stringPhase[s]) * amp * 4.0f * env; pts[i] = ImVec2(x, y+vib); }
            dl->AddPolyline(pts, segs+1, IM_COL32(0x9A,0xD8,0xFF,230), false, thick);
            dl->AddLine(ImVec2(fbX0, y), ImVec2(xStart, y), IM_COL32(150,150,155,120), thick);
            st.stringEnergy[s] *= 0.985f;
        } else { dl->AddLine(ImVec2(fbX0, y), ImVec2(fbX1, y), baseCol, thick); }

        if (targetString == s && targetFret >= 0) {
            const float x = (targetFret == 0) ? (fbX0 - 8.0f) : (fretX(targetFret - 1) + fretX(targetFret)) * 0.5f;
            dl->AddCircleFilled(ImVec2(x, y), 9.0f, IM_COL32(0x5A,0xA8,0xFF,200));
            char fb[16]; if (targetFinger > 0) std::snprintf(fb,sizeof(fb),"%d",targetFinger); else std::snprintf(fb,sizeof(fb),"%d",targetFret);
            const ImVec2 ts = ImGui::CalcTextSize(fb); dl->AddText(ImVec2(x - ts.x*0.5f, y - ts.y*0.5f), IM_COL32(10,10,10,255), fb);
        }
        if (st.detectedString == s && st.detectedFret >= 0) {
            const bool hit = (targetString == s && targetFret == st.detectedFret);
            const float x = (st.detectedFret == 0) ? (fbX0 - 8.0f) : (fretX(st.detectedFret - 1) + fretX(st.detectedFret)) * 0.5f;
            const float bendOff = std::clamp(st.detectedCents / 50.0f, -1.0f, 1.0f) * 6.0f;
            const ImU32 col = hit ? IM_COL32(0x3D,0xD6,0x7A,255) : IM_COL32(240,240,245,235);
            dl->AddCircleFilled(ImVec2(x, y + bendOff), 8.0f, col);
            char fb[8]; std::snprintf(fb,sizeof(fb),"%d",st.detectedFret); const ImVec2 ts = ImGui::CalcTextSize(fb);
            dl->AddText(ImVec2(x - ts.x*0.5f, y - ts.y*0.5f + bendOff), IM_COL32(20,20,20,255), fb);
        }
    }

    // Feedback toast
    if (st.lastVerdict != HitVerdict::None && (ImGui::GetTime() - st.lastVerdictTime) < 1.8) {
        const char* txt = " "; ImU32 col = IM_COL32(200,200,200,255);
        switch (st.lastVerdict) {
            case HitVerdict::Perfect: txt = "PERFECT!"; col = IM_COL32(0x3D,0xD6,0x7A,255); break;
            case HitVerdict::Good:    txt = "GOOD"; col = IM_COL32(0x6A,0xC8,0xFF,255); break;
            case HitVerdict::Early:   txt = "СПЕШИШЬ"; col = IM_COL32(255,190,80,255); break;
            case HitVerdict::Late:    txt = "ОТСТАЁШЬ"; col = IM_COL32(255,160,80,255); break;
            case HitVerdict::Miss:    txt = "МИМО"; col = IM_COL32(255,100,100,255); break;
            default: break;
        }
        dl->AddText(ImVec2(origin.x + 10, origin.y + topH + 2), col, txt);
        if (!st.lastAdvice.empty()) dl->AddText(ImVec2(origin.x + 110, origin.y + topH + 2), IM_COL32(180,185,195,220), st.lastAdvice.c_str());
    }

    // Mouse interaction
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##fretboard_hit", ImVec2(W, H));
    const bool hovered = ImGui::IsItemHovered();
    const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if (hovered && down && engine) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        int bestS = -1; float bestD = 9999.0f;
        for (int s = 0; s < nStr; ++s) { const float d = std::fabs(mp.y - stringY(s)); if (d < bestD) { bestD = d; bestS = s; } }
        int bestF = 0;
        for (int f = 0; f <= maxFret; ++f) { const float xL = (f == 0) ? fbX0 : fretX(f - 1); const float xR = fretX(f); if (mp.x >= xL && mp.x < xR) { bestF = f; break; } if (f==maxFret) bestF=maxFret; }
        if (bestS >= 0 && bestD < 18.0f) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || st.activeMouseString != bestS || st.activeMouseFret != bestF) {
                if (st.activeMouseString >= 0) engine->virtualGuitarNoteOff(st.activeMouseString);
                const int midi = prof.tuningMidi[(size_t)bestS] + bestF;
                engine->virtualGuitarNoteOn(bestS, bestF, midi, 0.85f);
                st.activeMouseString = bestS; st.activeMouseFret = bestF; st.stringEnergy[bestS] = 1.0f;
                st.detectedString = bestS; st.detectedFret = bestF; st.detectedMidi = midi; st.detectedHz = 440.0f * std::pow(2.0f, (midi - 69) / 12.0f); st.detectedCents = 0.0f;
                triggerGrade(st, bestS, bestF, st.playTimeSec);
            }
        }
    } else {
        if (st.activeMouseString >= 0 && engine && !down) { engine->virtualGuitarNoteOff(st.activeMouseString); st.activeMouseString = -1; st.activeMouseFret = -1; }
    }

    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + H + 4.0f));
    if (st.detectedString >= 0) {
        ImGui::Text("Нота: %s  | Струна %d, лад %d  | %.1f Гц  | %+0.0f центов",
            noteName(st.detectedMidi >= 0 ? st.detectedMidi : 0).c_str(), st.detectedString + 1, st.detectedFret, st.detectedHz, st.detectedCents);
    } else {
        ImGui::TextDisabled("Сыграйте ноту (клава/мышь/гитара) — гриф покажет позицию");
    }

    static double lastSave = 0.0;
    const double nowT = ImGui::GetTime();
    if (nowT - lastSave > 10.0) { st.grader.saveHeatmap(heatmapPath()); lastSave = nowT; }
}
