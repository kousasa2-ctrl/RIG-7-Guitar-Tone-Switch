#include "daw/RecorderDawWidget.h"
#include "daw/AudioExporter.h"
#include "ui/WidgetManager.h"
#include "audio/AudioEngine.h"
#include "core/Logger.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

static std::string openAudioFileDialog() {
#ifdef _WIN32
    char buf[MAX_PATH] = {};
    OPENFILENAMEA ofn{}; ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = "Audio Files\0*.wav;*.mp3;*.flac\0WAV\0*.wav\0MP3\0*.mp3\0FLAC\0*.flac\0All\0*.*\0";
    ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn)) return std::string(buf);
#endif
    return {};
}
static std::string saveFileDialogSimple(const char* defExt, const char* filter) {
#ifdef _WIN32
    char buf[MAX_PATH] = "export.wav";
    OPENFILENAMEA ofn{}; ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameA(&ofn)) return std::string(buf);
#else
    (void)defExt; (void)filter;
#endif
    return {};
}

static std::string fmtTime(double sec) {
    if (sec < 0) sec = 0;
    int m = (int)(sec / 60.0);
    double s = sec - m*60.0;
    char b[32]; std::snprintf(b,sizeof(b), "%02d:%04.1f", m, s);
    return b;
}

static void drainDawRecording(MiniDawEngine& eng) {
    float tmp[4096*2];
    for (;;) {
        size_t n = eng.drainRecording(tmp, 4096);
        if (n == 0) break;
        eng.appendRecStaging(tmp, n);
        if (eng.recStagingFrames() > (size_t)(eng.sampleRate()*60*10)) break;
    }
}

static void stopRecordingAndSave(RecorderDawState& st, bool addClip) {
    st.engine.setRecording(false);
    // drain remaining
    drainDawRecording(st.engine);
    std::string err, path;
    st.engine.finalizeRecording("recordings", path, err);
    if (!err.empty()) { st.status = err; riglog::error("DAW: " + err); return; }
    st.lastTakePath = path;
    st.status = "Сохранено: " + path;
    if (addClip) {
        std::string aerr; uint32_t aid = st.engine.addAssetFromFile(path, aerr);
        if (aid == 0) { st.status = "Записано, но не загружено: " + aerr; return; }
        // pick armed track
        TrackRole tr = TrackRole::Guitar;
        for (auto& t : st.engine.tracks()) if (t.armed) { tr = t.role; break; }
        st.engine.addClip(tr, aid, st.recStartPos, 0.0, -1.0);
        st.engine.publishSnapshot();
    }
}

void RenderRecorderDawWidget(WidgetState& w, float width, AudioEngine* engine, RecorderDawState& st) {
    MiniDawEngine& daw = st.engine;
    if (engine) {
        engine->setDawEngine(&daw);
        daw.setSampleRate(engine->sampleRate());
    }

    // Drain recording data each frame
    if (daw.isRecording()) {
        drainDawRecording(daw);
        PeakMinMax p{};
        while (daw.oscRing().pop(p)) {
            st.oscMin.push_back(p.minv);
            st.oscMax.push_back(p.maxv);
            if (st.oscMin.size() > 1200) { st.oscMin.erase(st.oscMin.begin()); st.oscMax.erase(st.oscMax.begin()); }
        }
    }

    // Handle preroll countdown
    if (st.prerollCounting) {
        const double elapsed = ImGui::GetTime() - st.prerollStart;
        const double remain = st.prerollSeconds - elapsed;
        if (remain <= 0.0) {
            st.prerollCounting = false;
            daw.beginRecordingCapture();
            st.oscMin.clear(); st.oscMax.clear();
            st.recStartPos = daw.positionSec();
            daw.setRecording(true);
            if (!daw.isPlaying()) daw.setPlaying(true);
            st.status = "Запись...";
        } else {
            ImGui::TextColored(ImVec4(1,0.8f,0.3f,1), "Pre-roll: %.0f...", std::ceil(remain));
        }
    }

    // Transport row
    if (ImGui::Button("|<")) { daw.setPosition(0.0); }
    ImGui::SameLine();
    const bool playing = daw.isPlaying();
    if (ImGui::Button(playing ? "Pause" : "Play")) {
        if (playing) daw.setPlaying(false); else { if (engine) daw.setSampleRate(engine->sampleRate()); daw.setPlaying(true); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) {
        const bool wasRec = daw.isRecording();
        daw.setPlaying(false);
        if (wasRec) stopRecordingAndSave(st, true);
        st.prerollCounting = false;
        daw.setPosition(0.0);
    }
    ImGui::SameLine();
    const bool rec = daw.isRecording();
    if (rec) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f,0.2f,0.2f,1));
    if (ImGui::Button(rec ? "● REC" : "● Rec")) {
        if (!rec) {
            if (engine) daw.setSampleRate(engine->sampleRate());
            daw.setRecSource((RecSource)st.recSource);
            if (st.preroll) { st.prerollCounting = true; st.prerollStart = ImGui::GetTime(); st.status = "Pre-roll..."; }
            else {
                daw.beginRecordingCapture();
                st.oscMin.clear(); st.oscMax.clear();
                st.recStartPos = daw.positionSec();
                daw.setRecording(true);
                if (!daw.isPlaying()) daw.setPlaying(true);
                st.status = "Запись...";
            }
        } else {
            stopRecordingAndSave(st, true);
        }
    }
    if (rec) ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Checkbox("Loop", &st.loop)) daw.setLoop(st.loop, st.loopA, st.loopB);
    ImGui::SameLine();
    ImGui::Checkbox("Pre-roll 2s", &st.preroll);

    // Source + timer
    ImGui::PushItemWidth(140.0f);
    const char* srcs[] = {"Гитара DI","Гитара Wet","Вокал","Микс"};
    if (ImGui::Combo("Источник", &st.recSource, srcs, 4)) daw.setRecSource((RecSource)st.recSource);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    // duration
    double total = 0.0;
    for (auto& c : daw.clips()) total = std::max(total, c.timelineStartSec + c.durationSec);
    ImGui::Text("%s / %s", fmtTime(daw.positionSec()).c_str(), fmtTime(total).c_str());
    ImGui::SameLine();
    if (ImGui::Button(st.expanded ? "Свернуть" : "Редактор")) st.expanded = !st.expanded;

    // Expanded toggle via widget manager setting too
    w.expanded = st.expanded;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float W = width - 24.0f;

    if (!st.expanded) {
        // Compact view
        const float H = 90.0f;
        dl->AddRectFilled(p0, ImVec2(p0.x+W,p0.y+H), IM_COL32(0x16,0x18,0x1C,255), 4.0f);
        dl->AddRect(p0, ImVec2(p0.x+W,p0.y+H), IM_COL32(0x32,0x35,0x3C,255), 4.0f);
        if (daw.isRecording() && !st.oscMin.empty()) {
            const size_t n = st.oscMin.size();
            for (size_t i=0;i<n;++i) {
                float x = p0.x + (float)i/(float)std::max<size_t>(1,n-1) * W;
                float yMid = p0.y + H*0.5f;
                float y1 = yMid - std::clamp(st.oscMax[i], -1.0f, 1.0f) * H*0.45f;
                float y2 = yMid - std::clamp(st.oscMin[i], -1.0f, 1.0f) * H*0.45f;
                ImU32 col = (std::fabs(st.oscMax[i]) > 0.94f || std::fabs(st.oscMin[i]) > 0.94f) ? IM_COL32(255,80,80,220) : IM_COL32(0x6A,0xE3,0xFF,220);
                dl->AddLine(ImVec2(x,y1), ImVec2(x,y2), col, 1.5f);
            }
        } else {
            // draw backing waveform
            auto asset = daw.assets().empty() ? nullptr : daw.assets()[0];
            // prefer backing track asset
            for (auto& c : daw.clips()) if (c.track == TrackRole::Backing) { asset = daw.findAsset(c.assetId); break; }
            if (asset && !asset->waveformPeaks.empty()) {
                const size_t n = asset->waveformPeaks.size();
                for (size_t i=0;i<n;++i) {
                    float x = p0.x + (float)i/(float)std::max<size_t>(1,n-1) * W;
                    float yMid = p0.y + H*0.5f;
                    float y1 = yMid - std::clamp(asset->waveformPeaks[i].second, -1.0f, 1.0f) * H*0.45f;
                    float y2 = yMid - std::clamp(asset->waveformPeaks[i].first, -1.0f, 1.0f) * H*0.45f;
                    dl->AddLine(ImVec2(x,y1), ImVec2(x,y2), IM_COL32(120,130,150,200), 1.0f);
                }
                // cursor
                if (asset->durationSec > 0.01) {
                    float cx = p0.x + (float)(daw.positionSec() / asset->durationSec) * W;
                    dl->AddLine(ImVec2(cx,p0.y), ImVec2(cx,p0.y+H), IM_COL32(255,220,120,220), 1.5f);
                }
                // A-B
                if (st.loop) {
                    float ax = p0.x + (float)(st.loopA / asset->durationSec) * W;
                    float bx = p0.x + (float)(st.loopB / asset->durationSec) * W;
                    dl->AddRectFilled(ImVec2(ax,p0.y), ImVec2(bx,p0.y+H), IM_COL32(255,220,120,30));
                }
            } else {
                dl->AddText(ImVec2(p0.x+8, p0.y+H*0.4f), IM_COL32(140,145,155,180), "Загрузите минус или запишите дубль");
            }
        }
        ImGui::Dummy(ImVec2(W,H));
        if (ImGui::Button("Загрузить минус")) {
            std::string pth = openAudioFileDialog();
            if (!pth.empty()) {
                std::string err; uint32_t aid = daw.addAssetFromFile(pth, err);
                if (aid) { daw.replaceBackingTrack(aid); st.status = "Минус загружен"; }
                else st.status = "Ошибка: " + err;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Слушать дубль")) { daw.setPlaying(!daw.isPlaying()); }
        ImGui::SameLine();
        if (ImGui::Button("Удалить дубль")) { daw.clearSelection(); for(auto& c: const_cast<std::vector<AudioClip>&>(daw.clips())) if(c.track!=TrackRole::Backing) c.selected=true; daw.deleteSelected(); st.status="Дубли удалены"; }
        ImGui::SameLine();
        if (ImGui::Button("Экспорт / Замена")) { st.showExport = true; }
    } else {
        // Expanded mini-DAW
        const float H = 240.0f;
        // Toolbar
        if (ImGui::Button("Курсор")) st.tool = 0; ImGui::SameLine();
        if (ImGui::Button("Ножницы")) st.tool = 1; ImGui::SameLine();
        ImGui::PushItemWidth(120); ImGui::SliderFloat("Зум", &st.zoom, 30.0f, 200.0f, "%.0f px/s"); ImGui::PopItemWidth();
        ImGui::SameLine();
        if (ImGui::Button("Экспорт / Замена")) st.showExport = true;

        // Track lanes
        const float laneH = 60.0f;
        const float leftW = 150.0f;
        ImGui::BeginChild("##dawlanes", ImVec2(W, laneH*3 + 10), true);
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        for (int ti=0; ti<3; ++ti) {
            auto& tr = daw.tracks()[(size_t)ti];
            ImGui::PushID(ti);
            ImGui::BeginGroup();
            ImGui::TextUnformatted(tr.title.c_str());
            ImGui::Checkbox("M", &tr.mute); ImGui::SameLine();
            ImGui::Checkbox("S", &tr.solo); ImGui::SameLine();
            bool armed = tr.armed;
            if (ImGui::Checkbox("●", &armed)) { for (auto& t: daw.tracks()) t.armed=false; tr.armed = armed; }
            ImGui::PushItemWidth(100); ImGui::SliderFloat("Vol", &tr.volume, 0.0f, 1.5f, "%.2f"); ImGui::PopItemWidth();
            ImGui::EndGroup();
            ImGui::SameLine();
            // timeline area
            ImVec2 lp = ImGui::GetCursorScreenPos();
            ImVec2 lsz(leftW > 0 ? W-leftW-40.0f : W-40.0f, laneH-8.0f);
            ldl->AddRectFilled(lp, ImVec2(lp.x+lsz.x, lp.y+lsz.y), IM_COL32(0x16,0x18,0x1C,255), 3.0f);
            ldl->AddRect(lp, ImVec2(lp.x+lsz.x, lp.y+lsz.y), IM_COL32(0x40,0x44,0x4C,255), 3.0f);
            // clips
            for (auto& c : daw.clips()) {
                if (c.track != tr.role) continue;
                auto a = daw.findAsset(c.assetId);
                float x0 = lp.x + (float)(c.timelineStartSec * st.zoom);
                float x1 = lp.x + (float)((c.timelineStartSec + c.durationSec) * st.zoom);
                if (x1 < lp.x || x0 > lp.x+lsz.x) continue;
                x0 = std::max(x0, lp.x); x1 = std::min(x1, lp.x+lsz.x);
                ldl->AddRectFilled(ImVec2(x0,lp.y+2), ImVec2(x1,lp.y+lsz.y-2), c.selected?IM_COL32(90,140,200,160):IM_COL32(70,110,160,130), 3.0f);
                ldl->AddRect(ImVec2(x0,lp.y+2), ImVec2(x1,lp.y+lsz.y-2), IM_COL32(140,180,230,200), 3.0f);
                // waveform
                if (a && !a->waveformPeaks.empty()) {
                    const size_t pn = a->waveformPeaks.size();
                    for (float x=x0; x<x1; x+=2.0f) {
                        double t = (double)((x - lp.x) / st.zoom) - c.timelineStartSec + c.sourceOffsetSec;
                        size_t pi = (size_t)std::clamp((long long)(t * (double)a->sampleRate / 256.0), 0LL, (long long)pn-1);
                        float yMid = lp.y + lsz.y*0.5f;
                        float y1 = yMid - a->waveformPeaks[pi].second * (lsz.y*0.4f);
                        float y2 = yMid - a->waveformPeaks[pi].first * (lsz.y*0.4f);
                        ldl->AddLine(ImVec2(x,y1), ImVec2(x,y2), IM_COL32(200,220,255,160), 1.0f);
                    }
                }
            }
            // cursor
            float cx = lp.x + (float)(daw.positionSec() * st.zoom);
            if (cx >= lp.x && cx <= lp.x+lsz.x) ldl->AddLine(ImVec2(cx,lp.y), ImVec2(cx,lp.y+lsz.y), IM_COL32(255,220,120,220), 1.5f);

            // click to select / split
            ImGui::SetCursorScreenPos(lp);
            ImGui::InvisibleButton(("##lane"+std::to_string(ti)).c_str(), lsz);
            if (ImGui::IsItemClicked()) {
                const float mx = ImGui::GetIO().MousePos.x;
                const double t = (double)((mx - lp.x) / st.zoom);
                if (st.tool == 1) {
                    // split clip at t
                    for (auto& c : daw.clips()) {
                        if (c.track != tr.role) continue;
                        if (t > c.timelineStartSec && t < c.timelineStartSec + c.durationSec) { daw.splitClip(c.clipId, t); st.status="Клип разрезан"; break; }
                    }
                } else {
                    daw.clearSelection();
                    for (auto& c : daw.clips()) {
                        if (c.track != tr.role) continue;
                        if (t >= c.timelineStartSec && t <= c.timelineStartSec + c.durationSec) { daw.selectClip(c.clipId, true); break; }
                    }
                    daw.setPosition(std::max(0.0, t));
                }
            }
            ImGui::Dummy(ImVec2(0, laneH-8.0f));
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (ImGui::Button("Удалить выбранное")) { daw.deleteSelected(); st.status="Удалено"; }
        ImGui::SameLine();
        if (ImGui::Button("Склеить дорожку")) {
            // consolidate armed track
            TrackRole tr = TrackRole::Guitar; for (auto& t: daw.tracks()) if (t.armed) tr=t.role;
            std::string err; if (daw.consolidateTrack(tr, err)==0) st.status = err; else st.status = "Склеено";
        }
    }

    // Export modal
    if (st.showExport) ImGui::OpenPopup("DAW Экспорт / Замена");
    if (ImGui::BeginPopupModal("DAW Экспорт / Замена", &st.showExport, ImGuiWindowFlags_AlwaysAutoResize)) {
        const char* scopes[] = {"FullMix","BackingOnly","VocalOnly","GuitarOnly"};
        const char* fmts[] = {"WAV 24-bit","FLAC","MP3 320k","OGG Opus"};
        ImGui::Combo("Область", &st.exportScope, scopes, 4);
        ImGui::Combo("Формат", &st.exportFormat, fmts, 4);
        ImGui::Checkbox("Нормализация / очистка вокала", &st.exportNormalize);
        ImGui::InputText("Путь", st.exportPath, sizeof(st.exportPath));

        auto doExport = [&](bool replaceBacking, bool replaceTrack){
            ExportOptions opt;
            opt.scope = (ExportScope)st.exportScope;
            opt.format = (ExportFormat)st.exportFormat;
            opt.normalize = st.exportNormalize;
            std::string out = st.exportPath[0] ? std::string(st.exportPath) : (std::filesystem::path("recordings")/"export.wav").string();
            // ensure extension
            std::filesystem::path op(out);
            if (opt.format==ExportFormat::Flac) op.replace_extension(".flac");
            else if (opt.format==ExportFormat::Mp3_320k) op.replace_extension(".mp3");
            else if (opt.format==ExportFormat::OggOpus) op.replace_extension(".ogg");
            else op.replace_extension(".wav");
            opt.outPath = op.string();
            std::string ff = "bin/ffmpeg.exe";
            if (!std::filesystem::exists(ff)) ff = (std::filesystem::path("..")/"bin"/"ffmpeg.exe").string();
            std::string finalPath, warn, err;
            auto snap = daw.snapshot();
            if (!snap) { st.status = "Нет snapshot"; return; }
            if (AudioExporter::Export(*snap, opt, ff, finalPath, warn, err)) {
                st.status = warn.empty() ? ("Экспорт: " + finalPath) : warn;
                if (replaceBacking) {
                    std::string aerr; uint32_t aid = daw.addAssetFromFile(finalPath, aerr);
                    if (aid) daw.replaceBackingTrack(aid); else st.status += " (replace err: "+aerr+")";
                }
                if (replaceTrack) {
                    TrackRole tr = (opt.scope==ExportScope::VocalOnly)?TrackRole::Vocal : (opt.scope==ExportScope::GuitarOnly)?TrackRole::Guitar : TrackRole::Backing;
                    std::string aerr; uint32_t aid = daw.addAssetFromFile(finalPath, aerr);
                    if (aid) { daw.addClip(tr, aid, 0.0, 0.0, -1.0); daw.publishSnapshot(); }
                }
            } else {
                st.status = "Ошибка экспорта: " + err;
            }
        };

        if (ImGui::Button("Заменить минус")) { doExport(true,false); st.showExport=false; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Заменить дорожку")) { doExport(false,true); st.showExport=false; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Сохранить на диск...")) {
            std::string pth = saveFileDialogSimple("wav", "WAV\0*.wav\0FLAC\0*.flac\0MP3\0*.mp3\0OGG\0*.ogg\0All\0*.*\0");
            if (!pth.empty()) { std::snprintf(st.exportPath,sizeof(st.exportPath), "%s", pth.c_str()); doExport(false,false); }
            st.showExport=false; ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена")) { st.showExport=false; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    if (!st.status.empty()) ImGui::TextWrapped("%s", st.status.c_str());
}
