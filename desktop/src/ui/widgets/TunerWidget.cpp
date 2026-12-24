#include "ui/widgets/TunerWidget.h"
#include "ui/WidgetManager.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static const char* kNoteNames12[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

struct InstOpt { const char* id; const char* label; };
static const InstOpt kInstruments[] = {
    {"electric", "Guitar"},
    {"acoustic", "Acoustic"},
    {"bass4",    "Bass 4"},
    {"bass5",    "Bass 5"},
    {"ukulele",  "Ukulele"},
    {"chromatic","Chromatic"},
};
struct PresetOpt { const char* id; const char* label; const char* instrument; };
static const PresetOpt kPresets[] = {
    {"guitar_standard","Standard","electric"},
    {"guitar_drop_d","Drop D","electric"},
    {"guitar_d_standard","D Standard","electric"},
    {"guitar_half_down","Eb Standard","electric"},
    {"guitar_open_g","Open G","electric"},
    {"acoustic_standard","Standard","acoustic"},
    {"acoustic_drop_d","Drop D","acoustic"},
    {"acoustic_dadgad","DADGAD","acoustic"},
    {"bass4_standard","Standard","bass4"},
    {"bass4_drop_d","Drop D","bass4"},
    {"bass5_standard","Standard","bass5"},
    {"ukulele_standard","Standard","ukulele"},
    {"chromatic","Chromatic","chromatic"},
};

static int findInstrumentIndex(const std::string& id) {
    for (int i = 0; i < (int)(sizeof(kInstruments)/sizeof(kInstruments[0])); ++i)
        if (id == kInstruments[i].id) return i;
    return 0;
}
static std::vector<const PresetOpt*> presetsForInstrument(const std::string& inst) {
    std::vector<const PresetOpt*> out;
    for (auto& p : kPresets) if (inst == p.instrument) out.push_back(&p);
    if (out.empty()) out.push_back(&kPresets[0]);
    return out;
}

static ImU32 lerpCol(ImU32 a, ImU32 b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [&](int shift){ return (int)(((a>>shift)&0xFF)*(1-t) + ((b>>shift)&0xFF)*t); };
    return IM_COL32(ch(0), ch(8), ch(16), ch(24));
}

static void drawDiamond(ImDrawList* dl, ImVec2 c, float r, ImU32 col, ImU32 border) {
    dl->AddQuadFilled(ImVec2(c.x, c.y-r), ImVec2(c.x+r, c.y), ImVec2(c.x, c.y+r), ImVec2(c.x-r, c.y), col);
    dl->AddQuad(ImVec2(c.x, c.y-r), ImVec2(c.x+r, c.y), ImVec2(c.x, c.y+r), ImVec2(c.x-r, c.y), border, 1.5f);
}

void RenderTunerWidget(WidgetState& w, float width, AudioEngine* /*engine*/, TunerWidgetState& st) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float W = std::max(320.0f, width - 24.0f);
    const float H = 340.0f; // fixed minimum; widget manager gives >=360
    const float pad = 10.0f;

    // Background
    dl->AddRectFilled(pos, ImVec2(pos.x+W,pos.y+H), IM_COL32(0x12,0x13,0x16,255), 8.0f);
    dl->AddRect(pos, ImVec2(pos.x+W,pos.y+H), IM_COL32(0x3A,0x3D,0x45,255), 8.0f);

    const bool hasSignal = st.hasSignal;
    const float cents = std::clamp(st.smoothCents, -50.0f, 50.0f);
    const bool inTune = hasSignal && std::fabs(st.smoothCents) <= 3.0f;
    const ImU32 accent = inTune ? IM_COL32(0x3D,0xD6,0x7A,255) : IM_COL32(0xFF,0xA0,0x3A,255);
    const ImU32 accentSoft = inTune ? IM_COL32(0x3D,0xD6,0x7A,90) : IM_COL32(0xFF,0xA0,0x3A,90);

    // Layout regions
    const float topH = H * 0.40f;
    const float dividerY = pos.y + topH;
    const float bottomY = dividerY;
    const float bottomH = H - topH;

    // ===== Top: grid + history graph =====
    {
        const float gx = pos.x + pad;
        const float gy = pos.y + pad;
        const float gw = W - pad*2.0f;
        const float gh = topH - pad*2.0f;
        dl->AddRectFilled(ImVec2(gx,gy), ImVec2(gx+gw,gy+gh), IM_COL32(0x0E,0x10,0x13,255), 4.0f);
        // grid
        const float midX = gx + gw*0.5f;
        const float midY = gy + gh*0.5f;
        for (int i = -5; i <= 5; ++i) {
            float x = midX + (float)i * (gw/10.0f);
            dl->AddLine(ImVec2(x,gy), ImVec2(x,gy+gh), (i==0) ? IM_COL32(220,225,235,120) : IM_COL32(60,65,75,90), (i==0)?1.5f:1.0f);
        }
        for (int j = -2; j <= 2; ++j) {
            float y = midY + (float)j * (gh/4.0f);
            dl->AddLine(ImVec2(gx,y), ImVec2(gx+gw,y), (j==0) ? IM_COL32(90,95,105,120) : IM_COL32(45,48,55,80), 1.0f);
        }
        // center vertical white line (0 cents)
        dl->AddLine(ImVec2(midX, gy), ImVec2(midX, gy+gh), IM_COL32(255,255,255,180), 1.5f);
        // green in-tune band
        const float bandPx = (3.0f/50.0f) * (gw*0.5f);
        dl->AddRectFilled(ImVec2(midX-bandPx, gy), ImVec2(midX+bandPx, gy+gh), IM_COL32(0x3D,0xD6,0x7A,18));

        // history curve (centsHistory) - newest at right, scrolls left
        const size_t N = TunerWidgetState::kHistory;
        std::vector<ImVec2> pts;
        pts.reserve(N);
        for (size_t i = 0; i < N; ++i) {
            const size_t idx = (st.historyPos + i) % N;
            if (!st.validHistory[idx]) continue;
            const float c = std::clamp(st.centsHistory[idx], -50.0f, 50.0f);
            const float x = gx + ((float)i / (float)(N-1)) * gw;
            const float y = midY - (c/50.0f) * (gh*0.42f);
            pts.push_back(ImVec2(x,y));
        }
        if (pts.size() >= 2) {
            for (size_t i = 1; i < pts.size(); ++i) {
                // color by y relative to center band
                float cval = ((midY - pts[i].y) / (gh*0.42f)) * 50.0f;
                ImU32 col = (std::fabs(cval) <= 3.0f) ? IM_COL32(0x3D,0xD6,0x7A,230) : IM_COL32(0xFF,0xA0,0x3A,230);
                dl->AddLine(pts[i-1], pts[i], col, 2.2f);
            }
            // glow last point
            if (hasSignal) dl->AddCircleFilled(pts.back(), 3.0f, accent);
        }
        // note label top-left
        if (hasSignal) {
            char nb[16]; std::snprintf(nb,sizeof(nb),"%s%d", kNoteNames12[st.noteIndex>=0?st.noteIndex%12:0], st.octave);
            dl->AddText(ImVec2(gx+6, gy+4), accent, nb);
            char hb[64]; std::snprintf(hb,sizeof(hb),"%.1f Hz", st.hz);
            dl->AddText(ImVec2(gx+6, gy+20), IM_COL32(170,175,185,210), hb);
        } else {
            dl->AddText(ImVec2(gx+6, gy+4), IM_COL32(150,155,165,200), "Нет сигнала - сыграйте ноту");
        }
    }

    // ===== Divider with diamond + cents number =====
    {
        const float lineY = dividerY;
        dl->AddLine(ImVec2(pos.x+pad, lineY), ImVec2(pos.x+W-pad, lineY), IM_COL32(70,75,85,200), 1.5f);
        const float midX = pos.x + W*0.5f;
        const float scaleW = W * 0.60f;
        // small ticks
        for (int c=-50; c<=50; c+=10) {
            float x = midX + ((float)c/50.0f) * (scaleW*0.5f);
            dl->AddLine(ImVec2(x,lineY-4), ImVec2(x,lineY+4), (c==0)?IM_COL32(220,220,230,180):IM_COL32(90,95,105,160), 1.0f);
        }
        // diamond slider
        const float dx = midX + (cents/50.0f) * (scaleW*0.5f);
        const float dy = lineY;
        const float dr = 17.0f;
        drawDiamond(dl, ImVec2(dx,dy), dr, accent, IM_COL32(255,255,255,170));
        char cb[16]; std::snprintf(cb,sizeof(cb),"%+0.0f", hasSignal ? st.smoothCents : 0.0f);
        if (!hasSignal) std::snprintf(cb,sizeof(cb),"--");
        ImVec2 csz = ImGui::CalcTextSize(cb);
        dl->AddText(ImVec2(dx - csz.x*0.5f, dy - csz.y*0.5f), IM_COL32(20,20,22,255), cb);
        // label "cents"
        const char* cl = "cents";
        ImVec2 clsz = ImGui::CalcTextSize(cl);
        dl->AddText(ImVec2(pos.x + W - pad - clsz.x, lineY - clsz.y - 6), IM_COL32(130,135,145,180), cl);
    }

    // ===== Bottom: headstock + controls =====
    {
        const float bx = pos.x + pad;
        const float by = bottomY + 18.0f;
        const float bw = W - pad*2.0f;
        const float bh = bottomH - 28.0f;

        // right-side controls panel
        const float ctrlW = 150.0f;
        const float headAreaW = bw - ctrlW - 10.0f;
        const float headX = bx;
        const float headY = by;
        const float headH = bh;

        // Determine layout by instrument
        const int nStrings = (int)st.strings.size() > 0 ? (int)st.strings.size() : 6;
        const bool bass = (st.instrumentId == "bass4" || st.instrumentId == "bass5");
        const bool uke = (st.instrumentId == "ukulele");
        const bool fourInline = bass || uke;

        // headstock body (fixed proportions, centered)
        ImVec2 hc(headX + headAreaW*0.5f, headY + headH*0.52f);
        float bodyW = fourInline ? 110.0f : 125.0f;
        float bodyH = 190.0f;
        if (bodyH > headH*0.92f) { bodyH = headH*0.92f; bodyW = bodyW * (bodyH/190.0f); }
        ImU32 wood1 = IM_COL32(0x5C,0x24,0x18,255); // #5C2418
        ImU32 wood2 = IM_COL32(0x3A,0x14,0x0C,255); // #3A140C
        ImU32 woodEdge = IM_COL32(0xC9,0xA0,0x7A,180);
        if (fourInline) {
            // elongated headstock (bass/uke)
            ImVec2 topL(hc.x-bodyW*0.42f, hc.y-bodyH*0.46f);
            ImVec2 topR(hc.x+bodyW*0.42f, hc.y-bodyH*0.46f);
            ImVec2 midR(hc.x+bodyW*0.50f, hc.y-bodyH*0.05f);
            ImVec2 botR(hc.x+bodyW*0.30f, hc.y+bodyH*0.50f);
            ImVec2 botL(hc.x-bodyW*0.30f, hc.y+bodyH*0.50f);
            ImVec2 midL(hc.x-bodyW*0.50f, hc.y-bodyH*0.05f);
            ImVec2 poly[6] = {topL,topR,midR,botR,botL,midL};
            dl->AddConvexPolyFilled(poly, 6, wood1);
            // simple gradient overlay
            dl->AddRectFilledMultiColor(ImVec2(hc.x-bodyW*0.5f, hc.y-bodyH*0.5f), ImVec2(hc.x+bodyW*0.5f, hc.y+bodyH*0.5f), IM_COL32(0,0,0,0), IM_COL32(0,0,0,40), IM_COL32(0,0,0,80), IM_COL32(0,0,0,20));
            dl->AddPolyline(poly, 6, woodEdge, ImDrawFlags_Closed, 2.0f);
            // rounded top cap
            dl->AddRectFilled(ImVec2(topL.x+2, topL.y-2), ImVec2(topR.x-2, topL.y+10), wood1, 6.0f);
        } else {
            // 3+3 guitar headstock: rounded top, wider shoulders, tapered neck
            ImVec2 p0(hc.x-bodyW*0.34f, hc.y-bodyH*0.48f); // top-left
            ImVec2 p1(hc.x+bodyW*0.34f, hc.y-bodyH*0.48f); // top-right
            ImVec2 p2(hc.x+bodyW*0.56f, hc.y-bodyH*0.18f); // shoulder R
            ImVec2 p3(hc.x+bodyW*0.46f, hc.y+bodyH*0.20f); // waist R
            ImVec2 p4(hc.x+bodyW*0.28f, hc.y+bodyH*0.50f); // neck R
            ImVec2 p5(hc.x-bodyW*0.28f, hc.y+bodyH*0.50f); // neck L
            ImVec2 p6(hc.x-bodyW*0.46f, hc.y+bodyH*0.20f); // waist L
            ImVec2 p7(hc.x-bodyW*0.56f, hc.y-bodyH*0.18f); // shoulder L
            ImVec2 poly[8] = {p0,p1,p2,p3,p4,p5,p6,p7};
            dl->AddConvexPolyFilled(poly, 8, wood1);
            // wood gradient (top lighter -> bottom darker)
            dl->AddRectFilledMultiColor(ImVec2(hc.x-bodyW*0.6f, hc.y-bodyH*0.5f), ImVec2(hc.x+bodyW*0.6f, hc.y+bodyH*0.52f), IM_COL32(0x6A,0x2A,0x1C,35), IM_COL32(0x6A,0x2A,0x1C,35), IM_COL32(0x10,0x06,0x04,90), IM_COL32(0x10,0x06,0x04,90));
            dl->AddPolyline(poly, 8, woodEdge, ImDrawFlags_Closed, 2.2f);
            // rounded top hint
            dl->AddLine(ImVec2(p0.x+6, p0.y-1), ImVec2(p1.x-6, p1.y-1), woodEdge, 2.0f);
        }
        // nut
        float nutW = bodyW * (fourInline ? 0.55f : 0.60f);
        float nutY = hc.y + bodyH*0.36f;
        dl->AddRectFilled(ImVec2(hc.x-nutW*0.5f, nutY), ImVec2(hc.x+nutW*0.5f, nutY+6.0f), IM_COL32(230,225,210,230), 1.0f);

        // string positions (left side low->high top-to-bottom for guitar 3+3 convention mapped visually)
        struct Peg { ImVec2 pegPos; ImVec2 nutPos; int stringIndex; bool left; };
        std::vector<Peg> pegs;
        pegs.clear();
        auto addPeg = [&](float px, float py, int sidx, bool left){
            float nx = hc.x - nutW*0.5f + (nutW * (float)(sidx + 1) / (float)(nStrings + 1));
            pegs.push_back({ImVec2(px,py), ImVec2(nx, nutY), sidx, left});
        };

        if (!fourInline) {
            // guitar 3+3: left side D A E (indices 2,1,0 top->bottom), right side G B E (3,4,5)
            int leftIdx[3] = {2,1,0};  // D, A, E
            int rightIdx[3] = {3,4,5}; // G, B, E
            for (int i=0;i<3;i++) {
                float y = hc.y - bodyH*0.28f + i*(bodyH*0.28f);
                addPeg(hc.x - bodyW*0.62f, y, leftIdx[i] < nStrings ? leftIdx[i] : i, true);
                addPeg(hc.x + bodyW*0.62f, y, rightIdx[i] < nStrings ? rightIdx[i] : i+3, false);
            }
        } else {
            // 4 or 5 inline on left/right alternating or all on one side? FastTune bass shows 4 in a row.
            // We'll do bass/uke as 2+2 or inline pairs; for 4 strings: 2 left, 2 right; for 5: 3 left 2 right.
            int leftCount = (nStrings + 1) / 2;
            int rightCount = nStrings - leftCount;
            // assign low strings to left bottom-up
            for (int i=0;i<leftCount;i++) {
                int sidx = leftCount - 1 - i; // bottom is lowest
                float y = hc.y - bodyH*0.30f + i*(bodyH*0.60f / std::max(1,leftCount-1 < 0 ? 1 : leftCount-1));
                if (leftCount == 1) y = hc.y;
                addPeg(hc.x - bodyW*0.62f, y, sidx, true);
            }
            for (int i=0;i<rightCount;i++) {
                int sidx = leftCount + i;
                float y = hc.y - bodyH*0.30f + i*(bodyH*0.60f / std::max(1,rightCount-1 < 0 ? 1 : rightCount-1));
                if (rightCount == 1) y = hc.y;
                addPeg(hc.x + bodyW*0.62f, y, sidx, false);
            }
        }

        // draw strings and pegs
        for (auto& p : pegs) {
            if (p.stringIndex < 0 || p.stringIndex >= nStrings) continue;
            const bool active = (st.activeStringIndex == p.stringIndex) || (st.autoMode && st.activeStringIndex == p.stringIndex);
            const bool isActive = (p.stringIndex == st.activeStringIndex);
            ImU32 stringCol = isActive ? IM_COL32(180,235,255,255) : IM_COL32(170,160,140,140);
            float thickness = isActive ? 2.4f : 1.2f;
            // string from nut to peg
            ImVec2 nutP = ImVec2(hc.x - nutW*0.5f + (nutW * (float)(p.stringIndex + 1) / (float)(nStrings + 1)), nutY);
            dl->AddLine(nutP, p.pegPos, stringCol, thickness);
            if (isActive) {
                dl->AddLine(nutP, p.pegPos, IM_COL32(120,210,255,70), 6.0f);
            }
            // peg (shaft + wing)
            ImU32 pegCol = isActive ? IM_COL32(220,235,255,255) : IM_COL32(200,195,185,220);
            ImU32 metal = IM_COL32(170,175,180,220);
            float shaftDir = p.left ? -1.0f : 1.0f;
            ImVec2 shaftEnd(p.pegPos.x + shaftDir*10.0f, p.pegPos.y);
            dl->AddLine(ImVec2(p.pegPos.x, p.pegPos.y), shaftEnd, metal, 3.0f);
            // wing
            dl->AddRectFilled(ImVec2(shaftEnd.x - 2.5f, shaftEnd.y - 8.0f), ImVec2(shaftEnd.x + 2.5f, shaftEnd.y + 8.0f), pegCol, 2.0f);
            dl->AddRect(ImVec2(shaftEnd.x - 2.5f, shaftEnd.y - 8.0f), ImVec2(shaftEnd.x + 2.5f, shaftEnd.y + 8.0f), IM_COL32(90,90,95,200), 2.0f);
            dl->AddCircleFilled(p.pegPos, 5.5f, pegCol);
            dl->AddCircle(p.pegPos, 5.5f, IM_COL32(80,70,60,220), 0, 1.5f);
            // note badge
            const char* note = (p.stringIndex < (int)st.strings.size()) ? st.strings[p.stringIndex].name.c_str() : "?";
            ImVec2 badgeC(p.pegPos.x + (p.left ? -22.0f : 22.0f), p.pegPos.y);
            const float br = 14.0f;
            bool hit = false;
            // click detection
            ImVec2 mouse = ImGui::GetIO().MousePos;
            float dist = std::sqrt((mouse.x-badgeC.x)*(mouse.x-badgeC.x) + (mouse.y-badgeC.y)*(mouse.y-badgeC.y));
            hit = dist <= br + 2.0f;
            ImU32 badgeBg = isActive ? IM_COL32(245,245,248,255) : (hit ? IM_COL32(90,95,105,255) : IM_COL32(55,58,65,220));
            ImU32 badgeText = isActive ? IM_COL32(25,25,28,255) : IM_COL32(230,232,236,230);
            dl->AddCircleFilled(badgeC, br, badgeBg);
            dl->AddCircle(badgeC, br, isActive ? accent : IM_COL32(90,95,105,200), 0, isActive ? 2.0f : 1.0f);
            ImVec2 tsz = ImGui::CalcTextSize(note);
            dl->AddText(ImVec2(badgeC.x - tsz.x*0.5f, badgeC.y - tsz.y*0.5f), badgeText, note);

            // invisible button for click
            ImGui::SetCursorScreenPos(ImVec2(badgeC.x - br, badgeC.y - br));
            char bid[32]; std::snprintf(bid,sizeof(bid),"##s%d", p.stringIndex);
            if (ImGui::InvisibleButton(bid, ImVec2(br*2, br*2))) {
                st.autoMode = false;
                st.activeStringIndex = p.stringIndex;
                if (st.onAutoMode) st.onAutoMode(false);
                if (st.onSelectString) st.onSelectString(p.stringIndex);
            }
        }

        // Controls on the right
        ImGui::SetCursorScreenPos(ImVec2(headX + headAreaW + 10.0f, headY + 6.0f));
        ImGui::BeginGroup();
        ImGui::PushID("tuner_controls");
        ImGui::SetNextItemWidth(ctrlW - 10.0f);
        int instIdx = findInstrumentIndex(st.instrumentId);
        if (ImGui::BeginCombo("##inst", kInstruments[instIdx].label)) {
            for (int i = 0; i < (int)(sizeof(kInstruments)/sizeof(kInstruments[0])); ++i) {
                const bool sel = (i == instIdx);
                if (ImGui::Selectable(kInstruments[i].label, sel)) {
                    st.instrumentId = kInstruments[i].id;
                    auto ps = presetsForInstrument(st.instrumentId);
                    if (!ps.empty()) st.presetId = ps.front()->id;
                    if (st.onInstrument) st.onInstrument(st.instrumentId);
                    if (st.onPreset) st.onPreset(st.presetId);
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        auto presetOpts = presetsForInstrument(st.instrumentId);
        const char* presetLabel = presetOpts.empty() ? st.presetId.c_str() : presetOpts[0]->label;
        for (auto* p : presetOpts) if (st.presetId == p->id) { presetLabel = p->label; break; }
        ImGui::TextColored(ImVec4(0.75f,0.77f,0.80f,1.0f), "%s", presetLabel);
        ImGui::SetNextItemWidth(ctrlW - 10.0f);
        if (ImGui::BeginCombo("##tuning", presetLabel)) {
            for (auto* p : presetOpts) {
                const bool sel = (st.presetId == p->id);
                if (ImGui::Selectable(p->label, sel)) {
                    st.presetId = p->id;
                    if (st.onPreset) st.onPreset(st.presetId);
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::Spacing();
        bool autoMode = st.autoMode;
        if (ImGui::Checkbox("Auto", &autoMode)) {
            st.autoMode = autoMode;
            if (st.onAutoMode) st.onAutoMode(st.autoMode);
            if (autoMode && st.onSelectString) st.onSelectString(-1);
        }
        ImGui::Spacing();
        if (hasSignal) {
            ImGui::TextColored(inTune ? ImVec4(0.24f,0.84f,0.48f,1.0f) : ImVec4(0.95f,0.75f,0.35f,1.0f), inTune ? "In tune" : "%+.1f ct", st.smoothCents);
        } else {
            ImGui::TextDisabled("--");
        }
        ImGui::PopID();
        ImGui::EndGroup();
    }

    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(ImVec2(W, H));
}

