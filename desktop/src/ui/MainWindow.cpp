#include "ui/MainWindow.h"
#include "ui/WidgetManager.h"
#include "ui/widgets/AudioVisualizerWidget.h"
#include "ui/widgets/SystemMonitorWidget.h"
#include "ui/widgets/TunerWidget.h"

#include <windows.h>
#include "AppPaths.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

#include <commdlg.h>
#include <Shlobj.h>
#include <shellapi.h>
#pragma comment(lib, "comdlg32")

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <dxgi.h>

#include "audio/AudioEngine.h"
#include "vst3/Vst3Host.h"
#include "api/RigCommandBus.h"
#include "net/RigNetBridge.h"
#include "net/RigBtBridge.h"
#include "vst3/GR7NativeApi.h"
#include "core/Logger.h"
#include "presets/NgrrLoader.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                            WPARAM wParam, LPARAM lParam);

namespace {
ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
bool g_imguiReady = false;
HWND g_child = nullptr;
Vst3Host* g_host = nullptr;
bool g_childPopupHidden = false;
bool g_shouldHidePlugin = false;

// Any ImGui popup/menu/modal must not be covered by the Win32 child
// window of the VST3 plugin: hide the container while a popup/modal is
// open and restore it when closed.
void syncPluginWindowVisibility() {
    if (!g_child || !g_imguiReady) return;
    if (g_shouldHidePlugin) {
        if (!g_childPopupHidden) {
            ShowWindow(g_child, SW_HIDE);
            g_childPopupHidden = true;
        }
    } else if (g_childPopupHidden) {
        ShowWindow(g_child, SW_SHOW);
        g_childPopupHidden = false;
    }
}
constexpr int kLeftWidth = 280;
int kTopHeight = 44;
bool g_niFull = true;
int g_editorCropX = 445;
int g_editorCropY = 158;
int g_editorRightCrop = 360;
int g_editorVisibleW = 860;
static bool g_showRightWidgets = true;

static float editorDpiScale() {
    HWND hwnd = g_child ? GetParent(g_child) : nullptr;
    if (!hwnd) hwnd = GetActiveWindow();
    UINT dpi = 96;
    if (hwnd) {
        // GetDpiForWindow (Win10+). Fall back to 96 if unavailable.
        typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
        static GetDpiForWindowFn fn = (GetDpiForWindowFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
        if (fn) dpi = fn(hwnd);
    }
    if (dpi == 0) dpi = 96;
    return static_cast<float>(dpi) / 96.0f;
}
int g_leftWidth = kLeftWidth;

void logDiag(const char* line) {
    std::ofstream f(AppPaths::logPathStr("gui_diag.log"), std::ios::app);
    f << line << "\n";
}

std::string userPresetDir() {
    const char* up = std::getenv("USERPROFILE");
    std::filesystem::path dir = up
        ? std::filesystem::path(up) / "Documents" / "Native Instruments" / "User Content" / "Guitar Rig 7" / "Rack Presets"
        : AppPaths::assetPath("user_presets");
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.string();
}

bool copyPresetToUser(const std::string& srcPath, const std::string& fileName, std::string& outPath) {
    if (srcPath.empty() || fileName.empty()) return false;
    outPath = (std::filesystem::path(userPresetDir()) / fileName).string();
    std::error_code ec;
    std::filesystem::copy_file(srcPath, outPath,
                               std::filesystem::copy_options::overwrite_existing, ec);
    return !ec;
}

bool pickFile(std::string& outPath, const wchar_t* filter) {
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;
    outPath = std::filesystem::path(buf).string();
    return !outPath.empty();
}

bool pickNgrrFile(std::string& outPath) {
    return pickFile(outPath, L"Guitar Rig Preset (*.ngrr)\0*.ngrr\0All Files (*.*)\0*.*\0");
}

bool pickFolder(std::string& outPath, const wchar_t* title) {
    wchar_t buf[MAX_PATH] = {};
    BROWSEINFOW bi{};
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    const BOOL ok = SHGetPathFromIDListW(pidl, buf);
    CoTaskMemFree(pidl);
    if (!ok) return false;
    outPath = std::filesystem::path(buf).string();
    return !outPath.empty();
}

struct WavData {
    std::vector<float> samples; // interleaved stereo
    unsigned int sampleRate = 48000;
};

static bool loadWavFile(const std::string& path, WavData& out) {
    std::ifstream f(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())), std::ios::binary);
    if (!f) f = std::ifstream(std::filesystem::path(path), std::ios::binary);
    if (!f) return false;
    auto rd16 = [&](uint16_t& v){ f.read(reinterpret_cast<char*>(&v),2); return (bool)f; };
    auto rd32 = [&](uint32_t& v){ f.read(reinterpret_cast<char*>(&v),4); return (bool)f; };
    auto rd32s = [&](int32_t& v){ f.read(reinterpret_cast<char*>(&v),4); return (bool)f; };
    char riff[4], wave[4]; f.read(riff,4); uint32_t riffSize=0; rd32(riffSize); f.read(wave,4);
    if (std::memcmp(riff,"RIFF",4)!=0 || std::memcmp(wave,"WAVE",4)!=0) return false;
    uint16_t audioFmt=0, numCh=0, bits=0, blockAlign=0; uint32_t fmtRate=0, byteRate=0, dataSize=0;
    bool gotFmt=false, gotData=false; std::vector<char> data;
    while (f && (!gotFmt || !gotData)) {
        char id[4]; if (!f.read(id,4)) break; uint32_t sz=0; if(!rd32(sz)) break;
        if (std::memcmp(id,"fmt ",4)==0) {
            rd16(audioFmt); rd16(numCh); rd32(fmtRate); rd32(byteRate); rd16(blockAlign); rd16(bits);
            if (sz > 16) f.seekg(static_cast<std::streamoff>(sz - 16), std::ios::cur);
            gotFmt = true;
        } else if (std::memcmp(id,"data",4)==0) {
            data.resize(sz); f.read(data.data(), sz); dataSize = sz; gotData = true;
        } else {
            f.seekg(static_cast<std::streamoff>(sz + (sz%2)), std::ios::cur);
        }
    }
    if (!gotFmt || !gotData || numCh == 0 || fmtRate == 0) return false;
    const size_t frames = (bits == 16 ? dataSize / (2 * numCh) : bits == 24 ? dataSize / (3 * numCh) : bits == 32 ? dataSize / (4 * numCh) : 0);
    if (frames == 0) return false;
    out.sampleRate = fmtRate;
    out.samples.assign(frames * 2, 0.0f);
    const unsigned char* p = reinterpret_cast<const unsigned char*>(data.data());
    for (size_t i=0;i<frames;i++) {
        for (int ch=0; ch<2; ++ch) {
            const int srcCh = (ch < numCh) ? ch : 0;
            float v = 0.0f;
            if (bits == 16) { int16_t s; std::memcpy(&s, p + (i*numCh+srcCh)*2, 2); v = s / 32768.0f; }
            else if (bits == 24) { int32_t s = (int32_t(p[(i*numCh+srcCh)*3]) | (int32_t(p[(i*numCh+srcCh)*3+1])<<8) | (int32_t(p[(i*numCh+srcCh)*3+2])<<16)); if (s & 0x800000) s |= ~0xFFFFFF; v = s / 8388608.0f; }
            else if (bits == 32) {
                if (audioFmt == 3) { float fv; std::memcpy(&fv, p + (i*numCh+srcCh)*4, 4); v = fv; }
                else { int32_t s; std::memcpy(&s, p + (i*numCh+srcCh)*4, 4); v = s / 2147483648.0f; }
            }
            out.samples[i*2 + ch] = v;
        }
    }
    return true;
}

static bool saveWavFile(const std::string& path, const std::vector<float>& stereo, unsigned int sampleRate) {
    std::ofstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return false;
    const uint16_t numCh = 2, bits = 16, audioFmt = 1;
    const uint32_t dataSize = static_cast<uint32_t>(stereo.size() * 2);
    const uint32_t byteRate = sampleRate * numCh * (bits/8);
    const uint16_t blockAlign = numCh * (bits/8);
    const uint32_t riffSize = 36 + dataSize;
    auto w16=[&](uint16_t v){ f.write(reinterpret_cast<const char*>(&v),2); };
    auto w32=[&](uint32_t v){ f.write(reinterpret_cast<const char*>(&v),4); };
    f.write("RIFF",4); w32(riffSize); f.write("WAVE",4);
    f.write("fmt ",4); w32(16); w16(audioFmt); w16(numCh); w32(sampleRate); w32(byteRate); w16(blockAlign); w16(bits);
    f.write("data",4); w32(dataSize);
    for (float s : stereo) {
        const float c = std::clamp(s, -1.0f, 1.0f);
        int16_t v = static_cast<int16_t>(c * 32767.0f);
        f.write(reinterpret_cast<const char*>(&v), 2);
    }
    return (bool)f;
}

bool pickSaveFile(std::string& outPath, const wchar_t* filter, const wchar_t* defExt) {
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return false;
    outPath = std::filesystem::path(buf).string();
    return !outPath.empty();
}

const std::string kFavoritesPath = AppPaths::assetPathStr("favorites.txt");

void loadFavorites(std::map<std::string, int>& favs) {
    std::ifstream in(kFavoritesPath);
    std::string line;
    while (std::getline(in, line)) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        try {
            favs[line.substr(tab + 1)] = std::stoi(line.substr(0, tab));
        } catch (...) {}
    }
}

void saveFavorites(const std::map<std::string, int>& favs) {
    std::ofstream out(kFavoritesPath, std::ios::trunc);
    for (const auto& [path, tag] : favs) out << tag << "\t" << path << "\n";
}

const std::string kBindingsPath = AppPaths::assetPathStr("bindings.txt");

void loadBindings(std::vector<std::string>& titles) {
    std::ifstream in(kBindingsPath);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) titles.push_back(line);
    }
}

void saveBindings(const std::vector<std::string>& titles) {
    std::ofstream out(kBindingsPath, std::ios::trunc);
    for (const auto& s : titles) out << s << "\n";
}

const std::map<std::string, std::vector<std::string>>& componentCatalog() {
    static const std::map<std::string, std::vector<std::string>> catalog = {
        {"Amplifiers", {"AC Box", "AC BOX XV", "Bass Invader", "Bass Pro", "Bass Rage", "Chicago", "Citrus", "Cool Plex", "Fire Breather", "Fire Seeker", "Gratifier", "High White", "Hot Plex", "Hot Solo+", "Jazz Amp", "Jump", "Lead 800", "Plex", "Rammfire", "Reverb Delight", "Super Fast 100", "Twang Reverb", "Tweed Delight", "Tweedman", "Ultrasonic", "Van 51"}},
        {"Cabinets", {"Cabinet IR Loader", "Control Room", "Control Room Pro", "Matched Cabinet", "Matched Cabinet Pro"}},
        {"Delay & Echo", {"Delay Man", "Psyche Delay", "Quad Delay", "Replika GR", "Tape Echo", "Traktor's Delay", "Twin Delay"}},
        {"Distortion", {"Big Fuzz", "Bite", "Cat", "Chainsaw", "Demon Distortion", "Distortion", "Fuzz", "Gain Booster", "IVP Stomp", "Mezone", "Kolor", "Red Fuzz", "Seattle Fuzz", "Skreamer", "Skreamer Deluxe", "Sledgehammer", "Traktor's Digital LoFi", "Traktor's Mulholland Drive", "TransAmp", "Treble Booster"}},
        {"Dynamics", {"Fast Comp", "Limiter", "Maximizer", "Noise Gate", "Noise Reduction", "Solid Bus Comp", "Solid Dynamics", "Stomp Compressor", "Supercharger", "Supercharger GT", "Transient Master", "Tube Compressor", "VC 160", "VC 2A", "VC 76", "Volume"}},
        {"EQ", {"Custom EQ", "Equalizer Graphic", "Equalizer Parametric", "Equalizer Shelving", "Solid EQ"}},
        {"Filters", {"Auto Filter", "Cry Wah", "Doppel-Filter", "Driver", "Filterbank", "Pro-Filter", "Real Wah", "Talk Wah", "Traktor's Formant Filter", "Traktor's Peak Filter", "Wah Wah"}},
        {"Legacy", {"Cabinets & Mics"}},
        {"Modifier", {"Analog Sequencer", "Envelope", "Input Level", "LFO", "Step Sequencer"}},
        {"Modulation", {"Choral", "Electric Lady", "Ensemble", "Flair", "Flanger Chorus", "Freak", "Phaser 9", "Phasis", "Rotator", "Stereo Tune", "Stoned Phaser", "Tape Wobble", "Tremolo", "Vintage Vibrato"}},
        {"Pitch", {"Harmonic Synthesizer", "Oktaver", "Pitch Pedal", "Resochord", "Traktor's Transpose Stretch"}},
        {"Reverb", {"Iceverb", "Little Reflektor", "Octaverb", "Raum", "RC 24", "RC 48", "Reflektor", "Replika Shimmer", "Spring Reverb", "Studio Reverb", "Traktor's Reverb", "Vintage Verb"}},
        {"Special FX", {"Grain Delay", "Noise Machine", "Ring Modulator", "Traktor's Beat Masher", "Traktor's Beat Slicer", "Traktor's Gater", "Traktor's Reverse Grain", "Traktor's Ringmod"}},
        {"Tools", {"Container", "Crossover", "Loop Machine Pro", "Split Mix", "Split M/S"}},
    };
    return catalog;
}

std::string categoryDisplay(const std::string& key) {
    static const std::map<std::string, std::string> names = {
        {"Amplifiers", "Усилители"}, {"Cabinets", "Кабинеты"},
        {"Delay & Echo", "Задержка и эхо"}, {"Distortion", "Искажение"},
        {"Dynamics", "Динамика"}, {"EQ", "Эквалайзер"},
        {"Filters", "Фильтры"}, {"Legacy", "Наследие"},
        {"Modifier", "Модификаторы"}, {"Modulation", "Модуляция"},
        {"Pitch", "Высота тона"}, {"Reverb", "Реверберация"},
        {"Special FX", "Спецэффекты"}, {"Tools", "Инструменты"}};
    const auto it = names.find(key);
    return it == names.end() ? key : it->second;
}

// Modern flat theme: graphite surfaces separated by tone/spacing, no 1px frames.
struct ModernTheme {
    ImVec4 bg{0x1A / 255.0f, 0x1B / 255.0f, 0x1E / 255.0f, 1.0f};        // #1A1B1E
    ImVec4 panel{0x1A / 255.0f, 0x1B / 255.0f, 0x1E / 255.0f, 1.0f};     // #1A1B1E
    ImVec4 card{0x24 / 255.0f, 0x26 / 255.0f, 0x2B / 255.0f, 1.0f};      // #24262B
    ImVec4 cardHover{0x2E / 255.0f, 0x31 / 255.0f, 0x38 / 255.0f, 1.0f}; // #2E3138
    ImVec4 border{0x32 / 255.0f, 0x35 / 255.0f, 0x3C / 255.0f, 1.0f};     // #32353C
    ImVec4 cardActive{0x2B / 255.0f, 0x6C / 255.0f, 0xB0 / 255.0f, 1.0f}; // #2B6CB0
    ImVec4 text{0xF0 / 255.0f, 0xF2 / 255.0f, 0xF5 / 255.0f, 1.0f};      // #F0F2F5
    ImVec4 textDim{0x8A / 255.0f, 0x90 / 255.0f, 0x9E / 255.0f, 1.0f};   // #8A909E
    ImVec4 accent{0x31 / 255.0f, 0x82 / 255.0f, 0xCE / 255.0f, 1.0f};    // #3182CE
    ImVec4 accentDim{0x2B / 255.0f, 0x6C / 255.0f, 0xB0 / 255.0f, 0.90f}; // #2B6CB0
    float windowRounding = 6.0f;
    float childRounding = 6.0f;
    float frameRounding = 5.0f;
    float grabRounding = 5.0f;
};

const ModernTheme& GetModernTheme() {
    static const ModernTheme theme;
    return theme;
}

void ApplyModernTheme() {
    const ModernTheme& th = GetModernTheme();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = th.windowRounding;
    st.ChildRounding = th.childRounding;
    st.FrameRounding = th.frameRounding;
    st.GrabRounding = th.grabRounding;
    st.PopupRounding = th.windowRounding;
    st.ScrollbarRounding = 9.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.WindowPadding = ImVec2(10.0f, 6.0f);
    st.FramePadding = ImVec2(8.0f, 3.0f);
    st.CellPadding = ImVec2(6.0f, 3.0f);
    st.ItemSpacing = ImVec2(8.0f, 4.0f);
    st.ItemInnerSpacing = ImVec2(4.0f, 3.0f);
    st.ScrollbarSize = 12.0f;

    ImGuiStyle& s = st;
    s.Colors[ImGuiCol_WindowBg] = th.bg;
    s.Colors[ImGuiCol_ChildBg] = th.panel;
    s.Colors[ImGuiCol_PopupBg] = th.panel;
    s.Colors[ImGuiCol_Border] = th.border;
    s.Colors[ImGuiCol_FrameBg] = th.card;
    s.Colors[ImGuiCol_FrameBgHovered] = th.cardHover;
    s.Colors[ImGuiCol_FrameBgActive] = th.cardActive;
    s.Colors[ImGuiCol_Text] = th.text;
    s.Colors[ImGuiCol_TextDisabled] = th.textDim;
    s.Colors[ImGuiCol_Button] = th.card;
    s.Colors[ImGuiCol_ButtonHovered] = th.cardHover;
    s.Colors[ImGuiCol_ButtonActive] = th.accentDim;
    s.Colors[ImGuiCol_Header] = th.card;
    s.Colors[ImGuiCol_HeaderHovered] = th.cardHover;
    s.Colors[ImGuiCol_HeaderActive] = th.accentDim;
    s.Colors[ImGuiCol_CheckMark] = th.accent;
    s.Colors[ImGuiCol_SliderGrab] = th.accent;
    s.Colors[ImGuiCol_SliderGrabActive] = th.accent;
    s.Colors[ImGuiCol_Separator] = th.border;
    s.Colors[ImGuiCol_ScrollbarBg] = th.panel;
    s.Colors[ImGuiCol_ScrollbarGrab] = th.cardActive;
    s.Colors[ImGuiCol_ScrollbarGrabHovered] = th.cardHover;
    s.Colors[ImGuiCol_ScrollbarGrabActive] = th.accentDim;
    s.Colors[ImGuiCol_Tab] = th.card;
    s.Colors[ImGuiCol_TabHovered] = th.cardHover;
    s.Colors[ImGuiCol_TabSelected] = th.accentDim;
    s.Colors[ImGuiCol_TitleBg] = th.panel;
    s.Colors[ImGuiCol_TitleBgActive] = th.panel;
    s.Colors[ImGuiCol_TitleBgCollapsed] = th.panel;
    s.Colors[ImGuiCol_ResizeGrip] = th.accentDim;
    s.Colors[ImGuiCol_TableHeaderBg] = th.card;
    s.Colors[ImGuiCol_TableBorderStrong] = th.border;
    s.Colors[ImGuiCol_TableBorderLight] = th.border;
    s.Colors[ImGuiCol_TextSelectedBg] = th.accentDim;
}

void createRt() {
    ID3D11Texture2D* back = nullptr;
    if (!g_swap || FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
    g_pd3dDevice->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}
void cleanupRt() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}
bool createD3D(HWND hwnd, int w, int h) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = w;
    sd.BufferDesc.Height = h;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                               nullptr, 0, D3D11_SDK_VERSION, &sd,
                                               &g_swap, &g_pd3dDevice, nullptr, &g_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                           nullptr, 0, D3D11_SDK_VERSION, &sd,
                                           &g_swap, &g_pd3dDevice, nullptr, &g_ctx);
    if (FAILED(hr)) return false;
    createRt();
    return true;
}
void cleanupD3D() {
    cleanupRt();
    if (g_swap) { g_swap->Release(); g_swap = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void placePlugin() {
    if (!g_child) return;
    HWND parent = GetParent(g_child);
    if (!parent) return;
    RECT rc;
    GetClientRect(parent, &rc);
    const int centerW = (std::max)(100, static_cast<int>(rc.right) - g_leftWidth);
    const int h = (std::max)(100, static_cast<int>(rc.bottom) - kTopHeight);
    // NI clamps onSize to its native editor size, so its right panel sits at
    // a fixed editor x and cannot be pushed out by a larger right crop.
    // Hide it by clipping the container to the rack viewport width,
    // flush against the browser divider (no centered black void).
    // visibleW is fixed and the minimum window width guarantees the
    // container never exceeds the center area, so the rack's right
    // edge (module power/delete buttons) stays inside on resize.
    // DPI: crop offsets/width are calibrated at 100% (96 DPI) and scaled for Windows display scaling.
    const float dpiS = editorDpiScale();
    const int cropX = g_niFull ? 0 : (int)std::lround(g_editorCropX * dpiS);
    const int cropY = g_niFull ? 0 : (int)std::lround(g_editorCropY * dpiS);
    const int rightCrop = g_niFull ? 0 : (int)std::lround(g_editorRightCrop * dpiS);
    const int visibleWScaled = (int)std::lround(g_editorVisibleW * dpiS);
    int w = g_niFull ? centerW : (std::min)(centerW, visibleWScaled);
    if (!g_niFull && g_showRightWidgets) {
        const int minPanelW = 340;
        if (centerW - w < minPanelW) w = (std::max)(280, centerW - minPanelW);
    } else if (!g_niFull && !g_showRightWidgets) {
        w = centerW;
    }
    const int contX = g_leftWidth;
    // In Rack mode cap the container height at the editor's actual
    // visible height (native view height minus the top crop), so no
    // band of container background shows below the last rack module.
    int contH = h;
    if (!g_niFull && g_host) {
        int vw = 0, vh = 0;
        if (g_host->editorViewSize(vw, vh)) {
            const int editorVisibleH = vh - cropY;
            if (editorVisibleH > 100) contH = (std::min)(h, editorVisibleH);
        }
    }
    MoveWindow(g_child, contX, kTopHeight, w, contH, TRUE);
    syncPluginWindowVisibility();
    if (g_host) {
        g_host->setEditorCropOffset(cropX, cropY);
        g_host->requestEditorResize(w + cropX + rightCrop, h + cropY);
    }
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(cs ? cs->lpCreateParams : nullptr));
    }
    if (g_imguiReady && ImGui::GetCurrentContext() != nullptr &&
        ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case WM_MOUSEACTIVATE:
            // Clicks in wrapper areas must activate this window and still be
            // delivered to ImGui (the plugin child HWND handles its own area).
            return MA_ACTIVATE;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = 1700;
            mmi->ptMinTrackSize.y = 640;
            return 0;
        }
        case WM_SIZE:
            if (g_pd3dDevice && g_swap && wParam != SIZE_MINIMIZED) {
                cleanupRt();
                g_swap->ResizeBuffers(0, LOWORD(lParam), HIWORD(lParam), DXGI_FORMAT_UNKNOWN, 0);
                createRt();
                placePlugin();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

HWND createMain(HINSTANCE inst) {
    __try {
        return CreateWindowExW(WS_EX_WINDOWEDGE, L"RigPkMainWindow", L"rig pk",
                               WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                               CW_USEDEFAULT, CW_USEDEFAULT, 1900, 980,
                               nullptr, nullptr, inst, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logDiag("CreateWindowExW SEH exception");
        return nullptr;
    }
}

void setupImGui(HWND hwnd) {
    logDiag("ImGui begin");
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigDebugHighlightIdConflicts = false;
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 18.0f,
                                 nullptr, io.Fonts->GetGlyphRangesCyrillic());
    if (io.Fonts->Fonts.empty())
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 18.0f,
                                     nullptr, io.Fonts->GetGlyphRangesCyrillic());
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    logDiag(io.Fonts->Fonts.empty() ? "font default" : "font cyrillic loaded");
    ApplyModernTheme();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_ctx);
    g_imguiReady = true;
    logDiag("ImGui ready");
}
}  // namespace

void MainWindow::saveHostState() {
    std::ofstream out(AppPaths::assetPathStr("host_state.txt"), std::ios::trunc);
    if (!out) return;
    out << "preset=" << currentPresetPath_ << "\n";
    out << "presetsDir=" << presetsDir_ << "\n";
    out << "browser=" << (browserVisible_ ? 1 : 0) << "\n";
    out << "cropX=" << g_editorCropX << "\n";
    out << "cropY=" << g_editorCropY << "\n";
    out << "rightCrop=" << g_editorRightCrop << "\n";
    out << "visibleW=" << g_editorVisibleW << "\n";
    out << "inputConfig=" << static_cast<int>(inputConfig_) << "\n";
    out << "inputDb=" << inputLevelDb_ << "\n";
    out << "outputDb=" << outputLevelDb_ << "\n";
    out << "gateThr=" << gateThresholdDb_ << "\n";
    out << "gate=" << (gateOn_ ? 1 : 0) << "\n";
    out << "limiter=" << (limiterOn_ ? 1 : 0) << "\n";
    out << "niFull=" << (niFull_ ? 1 : 0) << "\n";
    out << "autoRack=" << (autoRack_ ? 1 : 0) << "\n";
    out << "uiScale=" << uiScale_ << "\n";
    out << "showWidgets=" << (showRightWidgets_ ? 1 : 0) << "\n";
    out << "widgetLayout=" << widgets_.serialize() << "\n";
}

void MainWindow::loadHostState() {
    std::ifstream in(AppPaths::assetPathStr("host_state.txt"));
    if (!in) return;
    std::string savedPreset;
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        try {
            if (key == "preset") savedPreset = val;
            else if (key == "presetsDir") { if (!val.empty()) presetsDir_ = val; }
            else if (key == "browser") browserVisible_ = val == "1";
            else if (key == "cropX") { const int v = std::stoi(val); g_editorCropX = (v == 458 || v == 475 ? 445 : v); }
            else if (key == "cropY") g_editorCropY = std::stoi(val);
            else if (key == "rightCrop") g_editorRightCrop = std::stoi(val);
            else if (key == "visibleW") { const int v = std::stoi(val); g_editorVisibleW = (v == 655 || v == 860 ? 540 : v); }
            else if (key == "inputConfig") inputConfig_ = static_cast<InputConfig>(std::stoi(val));
            else if (key == "inputDb") inputLevelDb_ = std::stof(val);
            else if (key == "outputDb") outputLevelDb_ = std::stof(val);
            else if (key == "gateThr") gateThresholdDb_ = std::stof(val);
            else if (key == "gate") gateOn_ = val == "1";
            else if (key == "limiter") limiterOn_ = val == "1";
            else if (key == "niFull") niFull_ = val == "1";
            else if (key == "autoRack") autoRack_ = val == "1";
            if (key == "preset") savedPreset = val;
            else if (key == "presetsDir") { if (!val.empty()) presetsDir_ = val; }
            else if (key == "browser") browserVisible_ = val == "1";
        } catch (...) {}
    }
    g_leftWidth = browserVisible_ ? kLeftWidth : 0;
    g_niFull = niFull_;
    g_showRightWidgets = showRightWidgets_;
    if (engine_) {
        engine_->setInputConfig(inputConfig_);
        engine_->setInputGainDb(inputLevelDb_);
        engine_->setOutputGainDb(outputLevelDb_);
        engine_->setGateEnabled(gateOn_);
        engine_->setGateThresholdDb(gateThresholdDb_);
        engine_->setLimiterEnabled(limiterOn_);
    }
    if (!savedPreset.empty() && savedPreset != currentPresetPath_ && host_) {
        if (host_->loadPreset(savedPreset)) {
            currentPresetPath_ = savedPreset;
            currentPresetName_ = std::filesystem::path(savedPreset).stem().string();
        }
    }
}

bool MainWindow::create(Vst3Host& host, AudioEngine& engine,
                        const std::vector<std::string>& presets) {
    logDiag("create enter");
    host_ = &host;
    engine_ = &engine;
    g_host = &host;
    presets_ = presets;
    filtered_ = presets;
    catalog_.load(AppPaths::assetPathStr("presets_db"), presets_);
    if (!presets_.empty()) {
        currentPresetPath_ = presets_.front();
        currentPresetName_ = std::filesystem::path(currentPresetPath_).stem().string();
        abA_ = currentPresetPath_;
    }
    loadFavorites(favorites_);
    loadBindings(paramBindings_);

    // Register widgets (defaults). loadHostState() will restore layout/order.
    widgets_.registerWidget("audio_visualizer", "Живая анимация звука", true);
    widgets_.registerWidget("system_monitor", "Монитор системы и аудио", true);
    widgets_.registerWidget("tuner", "Тюнер", true);
    widgets_.registerWidget("metronome", "Метроном и Ритм", true);
        widgets_.registerWidget("fretboard", "Гриф / Табы / Виртуальная гитара", true);
    widgets_.registerWidget("recorder_daw", "Магнитофон и Мини-DAW", true);
    widgets_.registerWidget("tapedeck", "Магнитофон (Pre / Post)", false); // hidden legacy

    loadHostState();

    // If presets were not found (e.g. different PC / missing legacy path), try auto-discovery.
    auto rescanPresets = [&](const std::string& dir) {
        if (dir.empty()) return std::vector<std::string>{};
        return NgrrLoader::scan(dir);
    };
    {
        std::string scanLog;
        std::filesystem::path found = presetsDir_.empty() ? AppPaths::findPresetDir(&scanLog)
                                                          : std::filesystem::path(presetsDir_);
        if (!scanLog.empty()) riglog::info(std::string("Preset dir scan (UI fallback):\n") + scanLog);
        // If configured dir is empty/missing, try auto-discovery.
        if (found.empty() || !AppPaths::dirHasNgrr(found, 3)) {
            std::string scanLog2;
            auto found2 = AppPaths::findPresetDir(&scanLog2);
            if (!scanLog2.empty()) riglog::info(std::string("Preset dir scan (UI auto):\n") + scanLog2);
            if (!found2.empty()) found = found2;
        }
        // If we only have a tiny catalog (common when auto-pick landed on User Content with 1 file),
        // prefer a directory with a larger catalog.
        if (!found.empty()) {
            const int currentCount = static_cast<int>(presets_.size());
            const int foundCount = AppPaths::countNgrr(found, 3);
            if (presets_.empty() || (currentCount <= 2 && foundCount > currentCount)) {
                std::string scanLog3;
                auto best = AppPaths::findPresetDir(&scanLog3);
                if (!scanLog3.empty()) riglog::info(std::string("Preset dir scan (UI best):\n") + scanLog3);
                const int bestCount = best.empty() ? 0 : AppPaths::countNgrr(best, 3);
                if (bestCount > foundCount) found = best;
            }
        }
        const bool needRescan = presets_.empty() || (static_cast<int>(presets_.size()) <= 2 && !found.empty() && presetsDir_ != found.string());
        if (needRescan) {
            auto scanned = rescanPresets(found.string());
            if (!scanned.empty()) {
                presets_ = scanned;
                filtered_ = presets_;
                presetsDir_ = found.string();
                riglog::info(std::string("Presets found (UI rescan): ") + std::to_string(presets_.size()) + " in " + presetsDir_);
                catalog_.load(AppPaths::assetPathStr("presets_db"), presets_);
            } else if (presets_.empty()) {
                presetsDir_ = found.string();
                riglog::warn(std::string("No .ngrr presets found. Last dir: ") + presetsDir_);
            }
        }
    }

    // Auto-load a preset if none is active (first launch / missing saved path).
    if (host_) {
        const bool hasCurrent = !currentPresetPath_.empty() && std::filesystem::exists(std::filesystem::path(currentPresetPath_));
        if (!hasCurrent && !presets_.empty()) {
            // Prefer "800 Clean" if present, else first.
            std::string pick = presets_.front();
            for (const auto& p : presets_) {
                const std::string name = std::filesystem::path(p).stem().string();
                if (name == "800 Clean" || name == "800 clean") { pick = p; break; }
            }
            if (host_->loadPreset(pick)) {
                currentPresetPath_ = pick;
                currentPresetName_ = std::filesystem::path(pick).stem().string();
                abA_ = currentPresetPath_;
                riglog::info(std::string("Auto-loaded startup preset: ") + currentPresetName_);
            } else {
                riglog::warn(std::string("Auto-load startup preset failed: ") + pick);
            }
        }
    }

    // Widget draw callbacks
    widgets_.setDrawCallback("audio_visualizer", [this](WidgetState& w, float width) {
        RenderAudioVisualizerWidget(w, width, engine_, vizState_);
    });
    widgets_.setDrawCallback("system_monitor", [this](WidgetState& w, float width) {
        RenderSystemMonitorWidget(w, width, engine_, net_.get(), currentSampleRate_, currentBufferSize_, sysMonState_, bt_.get());
    });
    widgets_.setDrawCallback("tuner", [this](WidgetState& w, float width) {
        // Feed tuner ring from engine tap (UI thread, cheap). Heavy DSP runs in background thread.
        if (engine_) {
            tunerCore_.setEnabled(tunerOn_);
            if (!tunerThread_.joinable()) {
                tunerThreadStop_.store(false);
                tunerThread_ = std::thread([this]() {
                    while (!tunerThreadStop_.load(std::memory_order_relaxed)) {
                        if (tunerCore_.enabled()) tunerCore_.processPending();
                        std::this_thread::sleep_for(std::chrono::milliseconds(33));
                    }
                });
            }
            static std::vector<float> tmp;
            tmp.resize(4096);
            for (;;) {
                const std::size_t got = engine_->drainTunerMono(tmp.data(), tmp.size());
                if (got == 0) break;
                tunerCore_.pushAudioBlock(tmp.data(), got, engine_->sampleRate());
            }
            const auto snap = tunerCore_.snapshot();
            tunerState_.enabled = tunerOn_;
            tunerState_.hasSignal = snap.signalDetected;
            tunerState_.locked = snap.locked;
            tunerState_.autoMode = snap.autoMode;
            tunerState_.smoothHz = static_cast<float>(snap.detectedHz);
            tunerState_.hz = static_cast<float>(snap.detectedHz);
            tunerState_.smoothCents = static_cast<float>(snap.cents);
            tunerState_.conf = static_cast<float>(snap.confidence);
            tunerState_.rmsDb = snap.rmsDb;
            tunerState_.targetHz = snap.targetHz;
            tunerState_.noteIndex = snap.midiNote >= 0 ? (snap.midiNote % 12) : -1;
            tunerState_.octave = snap.midiNote >= 0 ? (snap.midiNote / 12 - 1) : 0;
            tunerState_.noteName = snap.noteName;
            tunerState_.activeStringIndex = snap.activeStringIndex;
            tunerState_.centsHistory = snap.centsHistory;
            tunerState_.validHistory = snap.validHistory;
            tunerState_.historyPos = snap.historyPos;
            tunerState_.strings.clear();
            tunerState_.strings.reserve(snap.strings.size());
            for (const auto& s : snap.strings) {
                TunerStringView sv; sv.name = s.name; sv.targetHz = s.targetHz; sv.midiNote = s.midiNote;
                tunerState_.strings.push_back(std::move(sv));
            }
            // keep instrument/presetId in sync with core selection
            switch (tunerCore_.instrument()) {
                case rig::tuner::InstrumentType::Chromatic: tunerState_.instrumentId = "chromatic"; break;
                case rig::tuner::InstrumentType::ElectricGuitar: tunerState_.instrumentId = "electric"; break;
                case rig::tuner::InstrumentType::AcousticGuitar: tunerState_.instrumentId = "acoustic"; break;
                case rig::tuner::InstrumentType::Bass4: tunerState_.instrumentId = "bass4"; break;
                case rig::tuner::InstrumentType::Bass5: tunerState_.instrumentId = "bass5"; break;
                case rig::tuner::InstrumentType::Ukulele: tunerState_.instrumentId = "ukulele"; break;
                default: tunerState_.instrumentId = "custom"; break;
            }
        }
        // Wire controls (idempotent)
        tunerState_.onInstrument = [this](const std::string& instrument) {
            using IT = rig::tuner::InstrumentType;
            IT t = IT::ElectricGuitar;
            if (instrument == "chromatic") t = IT::Chromatic;
            else if (instrument == "electric" || instrument == "electric_guitar" || instrument == "guitar") t = IT::ElectricGuitar;
            else if (instrument == "acoustic" || instrument == "acoustic_guitar") t = IT::AcousticGuitar;
            else if (instrument == "bass4" || instrument == "bass") t = IT::Bass4;
            else if (instrument == "bass5") t = IT::Bass5;
            else if (instrument == "ukulele") t = IT::Ukulele;
            else if (instrument == "custom") t = IT::Custom;
            tunerCore_.setInstrument(t);
        };
        tunerState_.onPreset = [this](const std::string& presetId) { tunerCore_.setTuningPreset(presetId); tunerState_.presetId = presetId; };
        tunerState_.onAutoMode = [this](bool autoMode) { tunerCore_.setAutoMode(autoMode); };
        tunerState_.onSelectString = [this](int idx) { tunerCore_.selectManualString(idx); };
        RenderTunerWidget(w, width, engine_, tunerState_);
    });
    widgets_.setDrawCallback("fretboard", [this](WidgetState& w, float width) {
        RenderFretboardWidget(w, width, engine_, fretboardState_, tunerState_);
    });
    widgets_.setHeightCallback("fretboard", [this](const WidgetState& w, float /*width*/) {
        return FretboardWidgetDesiredHeight(w, fretboardState_);
    });

    if (smokeFretboardTeacher_ || smokeFretboardMonitor_) {
        fretboardState_.mode = smokeFretboardMonitor_ ? 0 : 1;
        TabTrack demo;
        demo.title = "Demo Lead";
        demo.numStrings = 6;
        demo.tuningMidi = {64, 59, 55, 50, 45, 40};
        const int frets[] = {0, 2, 3, 5, 7, 9, 12, 10, 7, 5, 3, 2, 0};
        for (int i = 0; i < 28; ++i) {
            TabNote n;
            n.stringIdx = i % 6;
            n.fret = frets[i % 13];
            n.timeSec = i * 0.35;
            n.durationSec = 0.30;
            demo.notes.push_back(n);
        }
        fretboardState_.tracks.clear();
        fretboardState_.tracks.push_back(demo);
        fretboardState_.hasSong = true;
        fretboardState_.songTitle = "Smoke Demo";
        fretboardState_.selectedTrack = 0;
        fretboardState_.importStatus = "Загружено: Smoke Demo (1 тр.)";
        fretboardState_.playTimeSec = 1.2;
        // Make fretboard visible and prominent for screenshot
        for (auto& e : widgets_.entries()) { e.state.visible = (e.state.id == "fretboard"); }
        // move fretboard to front
        for (size_t i = 0; i < widgets_.entries().size(); ++i) {
            if (widgets_.entries()[i].state.id == "fretboard" && i != 0) {
                auto tmp = widgets_.entries()[i];
                widgets_.entries().erase(widgets_.entries().begin() + i);
                widgets_.entries().insert(widgets_.entries().begin(), tmp);
                break;
            }
        }
    }
    widgets_.setDrawCallback("metronome", [this](WidgetState& w, float width) {
        RenderMetronomeWidget(w, width, engine_, metronomeState_);
    });
    widgets_.setDrawCallback("recorder_daw", [this](WidgetState& w, float width) {
        RenderRecorderDawWidget(w, width, engine_, recorderDawState_);
    });
    widgets_.setDrawCallback("tapedeck", [this](WidgetState& w, float width) {
        (void)w; (void)width; ImGui::TextDisabled("Legacy tapedeck скрыт. Используйте виджет 'Магнитофон и Мини-DAW'.");
    });

    HINSTANCE inst = GetModuleHandleW(nullptr);
    // Graphite background matching ApplyModernTheme (#1A1B1E): without an
    // explicit class brush the container area below the plugin editor
    // erases to the default light brush and shows a pale rectangle
    // under the rack.
    static HBRUSH darkBgBrush = CreateSolidBrush(RGB(0x1A, 0x1B, 0x1E));
    WNDCLASSEXW wc = {};
    wc.hbrBackground = darkBgBrush;
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"RigPkMainWindow";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(101));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    if (!RegisterClassExW(&wc)) return false;
    HWND hwnd = createMain(inst);
    if (!hwnd) return false;
    hwnd_ = hwnd;
    if (!createD3D(hwnd, 1900, 980)) return false;
    ShowWindow(hwnd, SW_SHOW);
    setupImGui(hwnd);

    WNDCLASSEXW pc = {};
    pc.cbSize = sizeof(WNDCLASSEXW);
    pc.style = CS_HREDRAW | CS_VREDRAW;
    pc.hInstance = inst;
    pc.lpszClassName = L"RigPkVst3Container";
    pc.lpfnWndProc = DefWindowProcW;
    pc.hbrBackground = darkBgBrush;
    pc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassExW(&pc);
    g_child = CreateWindowExW(0, L"RigPkVst3Container", L"",
                              WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                              kLeftWidth, kTopHeight, 980, 754, hwnd,
                              nullptr, inst, nullptr);
    pluginHwnd_ = g_child;
    if (g_child) {
        host.openEditor(g_child);
        placePlugin();
        // Direct IPlugView::onSize crashes inside NI editor; let it handle WM_SIZE.
        logDiag("plugin view attached");
    }
    bus_ = std::make_unique<RigCommandBus>(host_, engine_);
    engine_->setPhoneAudioRings(&bus_->phoneInRing(), &bus_->phoneOutRing());
    net_ = std::make_unique<RigNetBridge>(*bus_);
    if (!net_->start()) logDiag("net bridge start failed (ports busy?)");
    bt_ = std::make_unique<RigBtBridge>(*bus_);
    if (!bt_->start()) {
        riglog::warn("RigBtBridge: not started (Bluetooth unavailable or error): " + bt_->lastError());
    }
    else logDiag("net bridge listening 8071/8072/8073");
    return true;
}

void MainWindow::run() {
    bool running = true;
    auto smokeStart = std::chrono::steady_clock::now();
    AudioMode mode = initialMode;
    unsigned int sampleRate = 48000;
    unsigned int bufferSize = 256;
    // showAudioSettings_ is a member (kept visible across frames).
    const char* instrumentChips[] = {"All", "Guitar", "Bass", "Drums", "Keys",
                                     "Vocal", "Synth", "Mixbus", "Pads", "Piano"};

    double hostRate = 48000.0;
    auto restart = [&]() {
        if (host_->loaded() &&
            std::fabs(static_cast<double>(sampleRate) - hostRate) > 0.5) {
            if (host_->setSampleRate(static_cast<double>(sampleRate)))
                hostRate = static_cast<double>(sampleRate);
        }
        engine_->stop();
        engine_->setVst3Host(host_);
        engine_->start(mode, sampleRate, bufferSize);
    };

    // Start audio immediately so preset/mode clicks are audible right away
    // (previously the engine stayed stopped until a mode button was clicked).
    restart();
    int frameNo = 0;

    // Tapedeck state (UI thread)
    WavData tapedeckPreWav;
    size_t tapedeckPrePos = 0;
    // tapedeck state moved to members
    double lastTapTempo_ = 0.0;
    (void)lastTapTempo_;

    // Undo/redo for VST parameter changes made through the UI (quick
    // panel sliders, pedal toggles, bound params). Each parameter keeps
    // its own value stack; undo pops the last state, redo re-applies it.
    std::map<uint32_t, std::vector<double>> paramHist;
    auto paramHistoryEmpty = [&]() {
        for (const auto& kv : paramHist) if (kv.second.size() > 1) return false;
        return true;
    };
    auto applyParam = [&](uint32_t id, double v) {
        auto& h = paramHist[id];
        if (h.empty()) h.push_back(host_->getParameter(id));
        h.push_back(v);
        if (bus_) bus_->paramSet(id, v); else host_->setParameter(id, v);
        presetModified_ = true;
    };
    auto undoParam = [&]() {
        for (auto it = paramHist.rbegin(); it != paramHist.rend(); ++it) {
            if (it->second.size() > 1) {
                it->second.pop_back();
                const double v = it->second.back();
                if (bus_) bus_->paramSet(it->first, v); else host_->setParameter(it->first, v);
                presetModified_ = true;
                return;
            }
        }
    };
    auto redoParam = [&]() {
        for (auto it = paramHist.rbegin(); it != paramHist.rend(); ++it) {
            if (it->second.size() < 2) continue;
            const double v = it->second.back();
            it->second.push_back(v);
            if (bus_) bus_->paramSet(it->first, v); else host_->setParameter(it->first, v);
            presetModified_ = true;
            return;
        }
    };

    while (running) {
        currentSampleRate_ = sampleRate;
        currentBufferSize_ = bufferSize;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        if (smoke && std::chrono::steady_clock::now() - smokeStart >
                         std::chrono::seconds((smokeOpenAmps_ || smokeFretboardTeacher_) ? 5 : 2)) {
            PostQuitMessage(0);
            break;
        }
        // Hide VST3 child while any modal/menu/popup is active (prevents overlap).
        const bool anyPopupOpen = (ImGui::GetCurrentContext() != nullptr) &&
            ImGui::IsPopupOpen((const char*)nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        g_shouldHidePlugin = showAudioSettings_ || showAbout_ || showSaveAs_ || anyPopupOpen;
        syncPluginWindowVisibility();

        ImGui_ImplWin32_NewFrame();
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        frameNo++;
        host_->applyPendingEditorResize();
        host_->applyOutputParams();
        ImGui::GetIO().FontGlobalScale = uiScale_;
        kTopHeight = (std::max)(40, static_cast<int>(44.0f * uiScale_));
        if (frameNo % 120 == 0) saveHostState();

        const float dispW = ImGui::GetIO().DisplaySize.x;
        const float dispH = ImGui::GetIO().DisplaySize.y;
        const ModernTheme& th = GetModernTheme();
        engine_->setLimiterEnabled(limiterOn_);

        // Tapedeck Pre: async-safe load (decode on UI thread, atomic swap into engine).
        if (tapedeckPreNeedLoad_) {
            tapedeckPreNeedLoad_ = false;
            riglog::info("TapedeckPre: opening file");
            std::wstring wpath = std::filesystem::path(tapedeckPrePath_).wstring();
            if (engine_->loadTapedeckPreFile(wpath)) {
                tapedeckPreLoadedName_ = std::filesystem::path(tapedeckPrePath_).filename().string();
                tapedeckPreError_.clear();
                presetStatus_ = "Tapedeck Pre: загружен " + tapedeckPreLoadedName_;
            } else {
                tapedeckPreError_ = engine_->tapedeckPreError();
                tapedeckPreLoadedName_.clear();
                presetStatus_ = "Tapedeck Pre: ошибка загрузки";
                riglog::error("TapedeckPre: " + tapedeckPreError_);
            }
        }
        // Tapedeck Post: drain captured audio to buffer while recording.
        if (tapedeckPostOn_) {
            auto chunk = engine_->takeTapedeckPost();
            if (!chunk.empty()) tapedeckPostBuf_.insert(tapedeckPostBuf_.end(), chunk.begin(), chunk.end());
            const size_t cap = 48000ull * 2ull * 60ull * 10ull;
            if (tapedeckPostBuf_.size() > cap) tapedeckPostBuf_.resize(cap);
        }

        auto accentBtn = [&](const char* label, bool active, ImVec2 size = ImVec2(0.0f, 0.0f)) {
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, th.accentDim);
            const bool pressed = ImGui::Button(label, size);
            if (active) ImGui::PopStyleColor();
            return pressed;
        };
        auto drawMeter = [&](float peakLin, float& hold, double& holdAt, float width) {
            const double now = ImGui::GetTime();
            if (peakLin > hold) { hold = peakLin; holdAt = now; }
            else if (now - holdAt > 1.2) hold = (std::max)(peakLin, hold * 0.985f);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(width, 12.0f));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + width, p.y + 12.0f),
                              ImGui::ColorConvertFloat4ToU32(th.card), 6.0f);
            const float frac = std::clamp(peakLin, 0.0f, 1.0f);
            if (frac > 0.001f) {
                dl->PushClipRect(p, ImVec2(p.x + width * frac, p.y + 12.0f), true);
                dl->AddRectFilledMultiColor(p, ImVec2(p.x + width, p.y + 12.0f),
                    IM_COL32(0x1F, 0xDB, 0x6B, 255), IM_COL32(0xFF, 0xB0, 0x00, 255),
                    IM_COL32(0xFF, 0x4D, 0x4D, 255), IM_COL32(0x1F, 0xDB, 0x6B, 255));
                dl->PopClipRect();
            }
            for (int seg = 1; seg < 6; ++seg) {
                const float sx = p.x + width * seg / 6.0f;
                dl->AddRectFilled(ImVec2(sx - 1.0f, p.y), ImVec2(sx + 1.0f, p.y + 12.0f),
                                  ImGui::ColorConvertFloat4ToU32(th.bg));
            }
            const float hx = p.x + width * std::clamp(hold, 0.0f, 1.0f);
            dl->AddLine(ImVec2(hx, p.y), ImVec2(hx, p.y + 12.0f),
                        ImGui::ColorConvertFloat4ToU32(th.accent), 2.0f);
        };

        auto drawKnob = [&](const char* id, float& value) -> bool {
            ImGui::PushID(id);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float sz = 34.0f;
            bool changed = false;
            ImGui::InvisibleButton(id, ImVec2(sz, sz));
            if (ImGui::IsItemActive()) {
                const float delta = -ImGui::GetIO().MouseDelta.y * 0.005f;
                if (delta != 0.0f) {
                    value = std::clamp(value + delta, 0.0f, 1.0f);
                    changed = true;
                }
            }
            if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0.0f) {
                value = std::clamp(value + ImGui::GetIO().MouseWheel * 0.05f, 0.0f, 1.0f);
                changed = true;
            }
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 c{p.x + sz * 0.5f, p.y + sz * 0.5f};
            dl->AddCircleFilled(c, sz * 0.5f, ImGui::ColorConvertFloat4ToU32(th.card), 24);
            const float ang = -2.35f + value * 4.7f;
            const ImVec2 tip{c.x + std::sin(ang) * sz * 0.34f, c.y - std::cos(ang) * sz * 0.34f};
            dl->AddLine(c, tip, ImGui::ColorConvertFloat4ToU32(th.accent), 2.0f);
            ImGui::PopID();
            return changed;
        };

        auto captureCurrentState = [&]() -> bool {
            if (currentPresetPath_.empty()) return false;
            GR7NativeApi api(*host_);
            return api.captureStateForPreset(currentPresetPath_);
        };
        auto loadPresetByPath = [&](const std::string& p) {
            if (p.empty()) return;
            riglog::setLastStage("preset:load");
            riglog::info("Preset load: " + p);
            recentPresets_.erase(std::remove(recentPresets_.begin(), recentPresets_.end(), p), recentPresets_.end());
            recentPresets_.insert(recentPresets_.begin(), p);
            if (recentPresets_.size() > 30) recentPresets_.resize(30);
            GR7NativeApi api(*host_);
            currentPresetPath_ = p;
            currentPresetName_ = std::filesystem::path(p).stem().string();
            presetSaved_ = false;
            presetModified_ = false;
            scrollParamsToTop_ = true;
            bool loaded = false;
            if (api.hasCachedState(p)) {
                loaded = host_->loadSessionState(api.stateCachePathFor(p));
                if (loaded) {
                    presetStatus_ = "Загружено из кэша VST3";
                    presetLoaded_ = true;
                    niFull_ = false;
                    g_niFull = false;
                    placePlugin();
                }
            }
            if (!loaded) {
                loaded = api.loadPresetFromFile(p);
                std::size_t sz = 0;
                std::uint64_t hh = 0;
                if (host_->sessionStateInfo(sz, hh)) {
                    dropBeforeSize_ = sz;
                    dropBeforeHash_ = hh;
                }
                host_->componentParamSignature(dropBeforeSig_, dropBeforeCount_);
                if (loaded) {
                    pendingDropFrames_ = 30;
                    presetStatus_ = "Загрузка пресета в редакторе...";
                } else {
                    presetStatus_ = "Не удалось загрузить пресет";
                }
            }
            masterVol_ = static_cast<float>(host_->getParameter(260));
            autoBaselineInit_ = false;
            autoPending_ = false;
            if (mode != AudioMode::Vst3Process) { mode = AudioMode::Vst3Process; restart(); }
        };
        auto filteredShown = [&]() {
            auto v = catalog_.filter(filters_, sort_);
            if (userContentOnly_ || presetQuickMode_ == 2) {
                std::erase_if(v, [](const PresetEntry* e) {
                    return e->path.find("User Content") == std::string::npos;
                });
            }
            if (favFilter_ >= 0) {
                std::erase_if(v, [&](const PresetEntry* e) {
                    auto it = favorites_.find(e->path);
                    return it == favorites_.end() || it->second != favFilter_;
                });
            }
            if (sort_ == PresetSort::FavoritesFirst) {
                std::stable_sort(v.begin(), v.end(), [&](const PresetEntry* a, const PresetEntry* b) {
                    const bool fa = favorites_.count(a->path) > 0;
                    const bool fb = favorites_.count(b->path) > 0;
                    if (fa != fb) return fa > fb;
                    return a->name < b->name;
                });
            } else if (sort_ == PresetSort::Recent) {
                auto pos = [&](const std::string& p)->int {
                    for (int i=0;i<(int)recentPresets_.size();++i) if (recentPresets_[i]==p) return i; return 999999;
                };
                std::stable_sort(v.begin(), v.end(), [&](const PresetEntry* a, const PresetEntry* b) {
                    int pa=pos(a->path), pb=pos(b->path);
                    if (pa!=pb) return pa < pb;
                    return a->name < b->name;
                });
            } else if (sort_ == PresetSort::Custom) {
                std::stable_partition(v.begin(), v.end(), [&](const PresetEntry* e) {
                    return favorites_.find(e->path) != favorites_.end();
                });
            }
            return v;
        };
        auto stepPreset = [&](int dir) {
            auto shownNow = filteredShown();
            if (shownNow.empty()) return;
            int idx = -1;
            for (int i = 0; i < static_cast<int>(shownNow.size()); ++i) {
                if (shownNow[static_cast<std::size_t>(i)]->path == currentPresetPath_) { idx = i; break; }
            }
            const int n = static_cast<int>(shownNow.size());
            const int next = ((idx + dir) % n + n) % n;
            loadPresetByPath(shownNow[static_cast<std::size_t>(next)]->path);
        };

        RigBusHandlers busH;
        busH.listPresets = [&]() {
            std::vector<std::pair<std::string, std::string>> out;
            for (const auto* e : filteredShown()) out.emplace_back(e->name, e->path);
            return out;
        };
        busH.currentPresetPath = [&]() { return currentPresetPath_; };
        busH.loadPreset = [&](const std::string& p) { loadPresetByPath(p); return !p.empty(); };
        busH.stepPreset = [&](int dir) { stepPreset(dir); return true; };
        busH.shufflePreset = [&]() {
            auto s = filteredShown();
            if (s.empty()) return false;
            static std::mt19937 rng{std::random_device{}()};
            std::uniform_int_distribution<std::size_t> dist(0, s.size() - 1);
            loadPresetByPath(s[dist(rng)]->path);
            return true;
        };
        busH.captureState = [&]() { return captureCurrentState(); };
        busH.getToggle = [&](const std::string& name) {
            if (name == "bypass") return mode == AudioMode::Passthrough;
            if (name == "test_tone") return mode == AudioMode::TestTone;
            if (name == "gate") return gateOn_;
            if (name == "limiter") return limiterOn_;
            if (name == "audio_engine") return audioEngineOn_;
            if (name == "tuner") return tunerOn_;
            if (name == "ni_full") return g_niFull;
            return false;
        };
        busH.inputModeName = [&]() {
            if (inputConfig_ == InputConfig::LeftMono) return std::string("L");
            if (inputConfig_ == InputConfig::RightMono) return std::string("R");
            return std::string("Stereo");
        };
        busH.setToggle = [&](const std::string& name, bool on, const std::string& value) {
            if (name == "bypass") { mode = on ? AudioMode::Passthrough : AudioMode::Vst3Process; restart(); }
            else if (name == "test_tone") { mode = on ? AudioMode::TestTone : AudioMode::Vst3Process; restart(); }
            else if (name == "gate") { gateOn_ = on; engine_->setGateEnabled(on); }
            else if (name == "limiter") { limiterOn_ = on; engine_->setLimiterEnabled(on); }
            else if (name == "audio_engine") { audioEngineOn_ = on; if (on) restart(); else engine_->stop(); }
            else if (name == "tuner") { tunerOn_ = on; }
            else if (name == "ni_full") {
                g_niFull = on; niFull_ = on;
                autoBaselineInit_ = false; autoPending_ = false; placePlugin();
            } else if (name == "input_mode") {
                const InputConfig c = value == "L" ? InputConfig::LeftMono
                                        : value == "R" ? InputConfig::RightMono
                                                     : InputConfig::Stereo;
                inputConfig_ = c;
                lrRight_ = (c == InputConfig::RightMono);
                engine_->setInputConfig(c);
            }
        };

        busH.isFavorite = [&](const std::string& path) { return favorites_.count(path) > 0; };
        busH.toggleFavorite = [&](const std::string& path) {
            if (path.empty()) return false;
            if (favorites_.count(path)) { favorites_.erase(path); return false; }
            favorites_[path] = 1; return true;
        };
        busH.presetTags = [&](const std::string& path, const std::string& category) -> std::vector<std::string> {
            const PresetEntry* e = nullptr;
            for (const auto& pe : catalog_.entries()) { if (pe.path == path) { e = &pe; break; } }
            if (!e) return {};
            if (category == "instrument") return e->instruments;
            if (category == "type") return e->types;
            if (category == "character") return e->characters;
            if (category == "amp") return e->amps;
            if (category == "genre") return e->genres;
            if (category == "author") return e->authors;
            return {};
        };
        busH.inputGainDb = [&]() { return (double)inputLevelDb_; };
        busH.outputGainDb = [&]() { return (double)outputLevelDb_; };
        busH.setInputGainDb = [&](double db) { inputLevelDb_ = std::clamp((float)db, -60.0f, 12.0f); engine_->setInputGainDb(inputLevelDb_); };
        busH.setOutputGainDb = [&](double db) { outputLevelDb_ = std::clamp((float)db, -60.0f, 12.0f); engine_->setOutputGainDb(outputLevelDb_); };
                busH.tunerState = [&]() {
                const auto snap = tunerCore_.snapshot();
                RigJson t = RigJson::makeObject();
                t.set("active", RigJson::makeBool(tunerOn_));
                t.set("hz", RigJson::makeNumber(snap.detectedHz));
                static const char* kNotes[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
                const int noteIdx = (snap.midiNote >= 0) ? (snap.midiNote % 12) : ((tunerState_.noteIndex >= 0 && tunerState_.noteIndex < 12) ? tunerState_.noteIndex : -1);
                t.set("note", RigJson::makeString(noteIdx >= 0 ? kNotes[noteIdx] : ""));
                t.set("octave", RigJson::makeNumber(snap.midiNote >= 0 ? (double)(snap.midiNote / 12 - 1) : (double)tunerState_.octave));
                t.set("cents", RigJson::makeNumber(snap.cents));
                t.set("signalDetected", RigJson::makeBool(snap.signalDetected));
                t.set("locked", RigJson::makeBool(snap.locked));
                t.set("autoMode", RigJson::makeBool(snap.autoMode));
                t.set("confidence", RigJson::makeNumber(snap.confidence));
                t.set("rmsDb", RigJson::makeNumber(snap.rmsDb));
                t.set("targetHz", RigJson::makeNumber(snap.targetHz));
                t.set("noteName", RigJson::makeString(snap.noteName));
                t.set("activeStringIndex", RigJson::makeNumber((double)snap.activeStringIndex));
                RigJson strings = RigJson::makeArray();
                for (size_t i = 0; i < snap.strings.size(); ++i) {
                    RigJson ss = RigJson::makeObject();
                    ss.set("name", RigJson::makeString(snap.strings[i].name));
                    ss.set("targetHz", RigJson::makeNumber(snap.strings[i].targetHz));
                    ss.set("midi", RigJson::makeNumber((double)snap.strings[i].midiNote));
                    strings.push(ss);
                }
                t.set("strings", strings);
                // centsHistory intentionally omitted from RG01 state (client accumulates locally) to reduce WS/Compose load.
                return t;
            };
        busH.metronomeState = [&]() {
            RigJson m = RigJson::makeObject();
            m.set("enabled", RigJson::makeBool(metronomeState_.enabled));
            m.set("bpm", RigJson::makeNumber((double)metronomeState_.bpm));
            m.set("beatsPerBar", RigJson::makeNumber((double)metronomeState_.beatsPerBar));
            m.set("volume", RigJson::makeNumber((double)metronomeState_.volume));
            return m;
        };
        busH.setMetronome = [&](const RigJson& data) {
            if (data.find("enabled")) metronomeState_.enabled = data.findBool("enabled", metronomeState_.enabled);
            if (data.find("bpm")) metronomeState_.bpm = std::clamp((float)data.findNumber("bpm", metronomeState_.bpm), 30.0f, 300.0f);
            if (data.find("beatsPerBar")) metronomeState_.beatsPerBar = std::clamp((int)data.findNumber("beatsPerBar", metronomeState_.beatsPerBar), 1, 12);
            if (data.find("volume")) metronomeState_.volume = std::clamp((float)data.findNumber("volume", metronomeState_.volume), 0.0f, 1.0f);
            if (engine_) {
                engine_->setMetronomeEnabled(metronomeState_.enabled);
                engine_->setMetronomeBpm(metronomeState_.bpm);
                engine_->setMetronomeVolume(metronomeState_.volume);
            }
        };
        busH.tapMetronome = [&]() {
            if (engine_) engine_->metronomeTapTempo();
            // keep local state roughly in sync
            const double now = ImGui::GetTime();
            metronomeState_.tapTimes.push_back(now);
            if (metronomeState_.tapTimes.size() > 6) metronomeState_.tapTimes.erase(metronomeState_.tapTimes.begin());
            if (metronomeState_.tapTimes.size() >= 2) {
                double sum=0; for (size_t i=1;i<metronomeState_.tapTimes.size();++i) sum += (metronomeState_.tapTimes[i]-metronomeState_.tapTimes[i-1]);
                const double avg = sum / (double)(metronomeState_.tapTimes.size()-1);
                if (avg > 0.1) metronomeState_.bpm = std::clamp((float)(60.0/avg), 40.0f, 240.0f);
            }
        };
        busH.setTunerInstrument = [&](const std::string& instrument) {
            using IT = rig::tuner::InstrumentType;
            IT t = IT::ElectricGuitar;
            if (instrument == "chromatic") t = IT::Chromatic;
            else if (instrument == "electric" || instrument == "electric_guitar" || instrument == "guitar") t = IT::ElectricGuitar;
            else if (instrument == "acoustic" || instrument == "acoustic_guitar") t = IT::AcousticGuitar;
            else if (instrument == "bass4" || instrument == "bass") t = IT::Bass4;
            else if (instrument == "bass5") t = IT::Bass5;
            else if (instrument == "ukulele") t = IT::Ukulele;
            else if (instrument == "custom") t = IT::Custom;
            tunerCore_.setInstrument(t);
        };
        busH.setTunerTuning = [&](const std::string& presetId) {
            tunerCore_.setTuningPreset(presetId);
        };
        busH.setTunerAuto = [&](bool autoMode) {
            tunerCore_.setAutoMode(autoMode);
        };
        busH.selectTunerString = [&](int stringIndex) {
            tunerCore_.selectManualString(stringIndex);
        };
        busH.telemetryState = [&]() {
            RigJson tel = RigJson::makeObject();
            tel.set("rttMs", RigJson::makeNumber(0.0));
            tel.set("jitterMs", RigJson::makeNumber(0.0));
            tel.set("packetLossPct", RigJson::makeNumber(0.0));
            tel.set("bitrateKbps", RigJson::makeNumber(0.0));
            tel.set("routeMode", RigJson::makeString(bus_ && bus_->phoneAudioActive() ? "LAN Direct" : "Idle"));
            return tel;
        };

        auto resolveAutoPreset = [&]() -> bool {
            // Exact preset-name parameter wins over the Left_Browser slot
            // (the user may have picked a different preset inside NI);
            // substring matching is avoided to prevent false binding.
            for (const auto& e : host_->parameterCache()) {
                std::string title = e.title;
                for (char& c : title)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (title.find("preset") == std::string::npos ||
                    title.find("volume") != std::string::npos)
                    continue;
                const std::string name = host_->paramValueString(e.id);
                if (name.size() < 3) continue;
                for (const auto& pp : presets_) {
                    const std::string stem = std::filesystem::path(pp).stem().string();
                    if (stem == name) {
                        currentPresetPath_ = pp;
                        currentPresetName_ = stem;
                        return true;
                    }
                }
            }
            return !currentPresetPath_.empty();
        };
        auto pollAutoCapture = [&]() {
            std::uint64_t sig = 0;
            std::size_t cnt = 0;
            if (!host_->componentParamSignature(sig, cnt)) return;
            std::size_t sz = 0;
            std::uint64_t hh = 0;
            host_->sessionStateInfo(sz, hh);
            if (!autoBaselineInit_) {
                lastAutoSig_ = sig;
                lastAutoCount_ = cnt;
                lastAutoSize_ = sz;
                lastAutoHash_ = hh;
                autoBaselineInit_ = true;
                autoPending_ = false;
                return;
            }
            // Hash-only changes on an empty rack are drop metadata (~9
            // bytes), not a loaded rack: module-full states are ~5.3 KB
            // vs ~3.6 KB empty, so require size for hash-only detection.
            const bool changed = (sig != lastAutoSig_) || (cnt != lastAutoCount_) ||
                                 (sz > lastAutoSize_ + 100) ||
                                 (hh != lastAutoHash_ && sz > 4500);
            if (!changed) {
                autoPending_ = false;
                autoPendingStable_ = 0;
                autoPendingAge_ = 0;
                return;
            }
            if (pendingDropFrames_ > 0) return;
            ++autoPendingAge_;
            if (!autoPending_ || sig != autoPendingSig_ || hh != autoPendingHash_ ||
                sz != autoPendingSize_) {
                autoPending_ = true;
                autoPendingSig_ = sig;
                autoPendingSize_ = sz;
                autoPendingHash_ = hh;
                autoPendingStable_ = 0;
            } else if (++autoPendingStable_ >= 1) {
                // Same signature/state on two consecutive polls: the rack
                // finished loading inside the NI editor. Capture once.
                if (resolveAutoPreset()) {
                    GR7NativeApi api(*host_);
                    if (api.captureStateForPreset(currentPresetPath_)) {
                        presetStatus_ = "Автосохранено из редактора NI";
                        presetLoaded_ = true;
                        if (autoRack_) autoRackCountdown_ = 12;
                    }
                }
                lastAutoSig_ = sig;
                lastAutoCount_ = cnt;
                lastAutoSize_ = sz;
                lastAutoHash_ = hh;
                autoPending_ = false;
                autoPendingStable_ = 0;
                autoPendingAge_ = 0;
                return;
            }
            if (autoPendingAge_ > 20) {
                // State keeps mutating (still loading): adopt it as the
                // baseline instead of pending a capture forever.
                lastAutoSig_ = sig;
                lastAutoCount_ = cnt;
                lastAutoSize_ = sz;
                lastAutoHash_ = hh;
                autoPending_ = false;
                autoPendingStable_ = 0;
                autoPendingAge_ = 0;
            }
        };

        if (!startupPresetApplied_) {
            startupPresetApplied_ = true;
            if (!currentPresetPath_.empty()) loadPresetByPath(currentPresetPath_);
            if (!presetLoaded_) {
                niFull_ = true;
                g_niFull = true;
                placePlugin();
            }
        }
        if (pendingDropFrames_ > 0 && --pendingDropFrames_ == 0) {
            std::size_t sz = 0;
            std::uint64_t hh = 0;
            std::uint64_t sig = 0;
            std::size_t sigCount = 0;
            host_->componentParamSignature(sig, sigCount);
            const bool grew = host_->sessionStateInfo(sz, hh) &&
                (sz > dropBeforeSize_ + 100 || sig != dropBeforeSig_ || sigCount != dropBeforeCount_);
            if (grew) {
                if (captureCurrentState())
                    presetStatus_ = "Пресет загружен, состояние закэшировано";
                presetLoaded_ = true;
                niFull_ = false;
                g_niFull = false;
                placePlugin();
            } else {
                presetStatus_ = "Пресет загружен; для правки цепи откройте Полный вид NI";
            }
        }

        if (bus_) bus_->pump(busH);
        if (niFull_ && ++autoPollFrames_ >= 20) {
            autoPollFrames_ = 0;
            pollAutoCapture();
        }
        if (autoRackCountdown_ > 0 && --autoRackCountdown_ == 0 && niFull_) {
            niFull_ = false;
            g_niFull = false;
            placePlugin();
        }

        // ---- Top_Header: clean, spacious row ----
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(dispW, static_cast<float>(kTopHeight)));
        ImGui::Begin("##top", nullptr,
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
        ImGui::AlignTextToFramePadding();
        const float bh = 28.0f * uiScale_;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 4.0f));

        // Left group: brand + menu + browser
        ImGui::TextColored(th.accent, "RIG PK");
        ImGui::SameLine();
        if (accentBtn("Меню", false, ImVec2(54, bh))) ImGui::OpenPopup("##mainmenu");
        if (ImGui::BeginPopup("##mainmenu")) {
            if (ImGui::BeginMenu("Файл")) {
                if (ImGui::MenuItem("Создать...")) {
                    if (!presets_.empty()) { if (bus_) bus_->presetLoad(presets_.front(), busH); else loadPresetByPath(presets_.front()); }
                }
                if (ImGui::MenuItem("Импорт...")) {
                    std::string picked;
                    if (pickNgrrFile(picked)) {
                        bool known = false;
                        for (const auto& pp : presets_) known = known || (pp == picked);
                        if (!known) { presets_.push_back(picked); catalog_.load(AppPaths::assetPathStr("presets_db"), presets_); }
                        if (bus_) bus_->presetLoad(picked, busH); else loadPresetByPath(picked);
                    }
                }
                if (ImGui::MenuItem("Сохранить", nullptr, false, !currentPresetPath_.empty())) {
                    std::string out;
                    if (copyPresetToUser(currentPresetPath_,
                                         std::filesystem::path(currentPresetPath_).filename().string(), out)) {
                        bool known = false;
                        for (const auto& pp : presets_) known = known || (pp == out);
                        if (!known) { presets_.push_back(out); catalog_.load(AppPaths::assetPathStr("presets_db"), presets_); }
                        presetSaved_ = true;
                        if (bus_) bus_->presetCapture(busH); else captureCurrentState();
                        presetStatus_ = "Пресет сохранён в пользовательскую библиотеку";
                    }
                }
                if (ImGui::MenuItem("Сохранить как...")) {
                    std::snprintf(saveAsName_, sizeof(saveAsName_), "%s", currentPresetName_.c_str());
                    showSaveAs_ = true;
                }
                if (ImGui::MenuItem("Сохранить состояние сессии...")) {
                    std::string p;
                    if (pickSaveFile(p, L"VST3 Session (*.state)\0*.state\0All Files (*.*)\0*.*\0", L"state"))
                        host_->saveSessionState(p);
                }
                if (ImGui::MenuItem("Загрузить состояние сессии...")) {
                    std::string p;
                    if (pickFile(p, L"VST3 Session (*.state)\0*.state\0All Files (*.*)\0*.*\0")) {
                        if (host_->loadSessionState(p))
                            masterVol_ = static_cast<float>(host_->getParameter(260));
                    }
                }
                if (ImGui::MenuItem("Настройки...")) showAudioSettings_ = true;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Вид")) {
                if (ImGui::BeginMenu("Масштаб")) {
                    const float scales[] = {0.75f,0.85f,1.0f,1.15f,1.3f,1.5f,1.75f,2.0f};
                    for (float s : scales) {
                        char lab[16]; std::snprintf(lab, sizeof(lab), "%.0f%%", s * 100.0f);
                        if (ImGui::MenuItem(lab, nullptr, std::fabs(uiScale_ - s) < 0.01f)) { uiScale_ = s; ImGui::GetIO().FontGlobalScale = uiScale_; }
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Только стойка (обрезанный редактор)", nullptr, !g_niFull)) {
                    g_niFull = false; niFull_ = false; autoBaselineInit_ = false; autoPending_ = false; placePlugin();
                }
                if (ImGui::MenuItem("Полный редактор NI", nullptr, g_niFull)) {
                    g_niFull = true; niFull_ = true; autoBaselineInit_ = false; autoPending_ = false; placePlugin();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Авто-стойка после захвата", nullptr, autoRack_)) autoRack_ = !autoRack_;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Правка")) {
                if (ImGui::MenuItem("Отменить", "Ctrl+Z", false, !paramHistoryEmpty())) undoParam();
                if (ImGui::MenuItem("Повторить", "Ctrl+Y", false, !paramHistoryEmpty())) redoParam();
                ImGui::MenuItem("Вырезать", "Ctrl+X", false, false);
                ImGui::MenuItem("Копировать", "Ctrl+C", false, false);
                ImGui::MenuItem("Вставить", "Ctrl+V", false, false);
                ImGui::MenuItem("Удалить", "Del", false, false);
                ImGui::MenuItem("Выделить все", "Ctrl+A", false, false);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Справка")) {
                if (ImGui::MenuItem("Открыть лог")) {
                    const std::wstring lp = riglog::path();
                    ShellExecuteW(nullptr, L"open", lp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                if (ImGui::MenuItem("О программе rig pk")) showAbout_ = true;
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (accentBtn("Браузер", browserVisible_, ImVec2(70, bh))) {
            browserVisible_ = !browserVisible_;
            g_leftWidth = browserVisible_ ? kLeftWidth : 0;
            placePlugin();
        }

        ImGui::SameLine();
        if (accentBtn("Виджеты", showRightWidgets_, ImVec2(78, bh))) {
            showRightWidgets_ = !showRightWidgets_;
            g_showRightWidgets = showRightWidgets_;
            placePlugin();
        }

        // Center group: preset name, input mode, IN/OUT meters + gains
        ImGui::SameLine(0.0f, 18.0f);
        {
            std::string pname = currentPresetName_.empty() ? "Нет пресета" : currentPresetName_;
            if (presetModified_) pname += " *";
            ImGui::TextColored(th.text, "%s", pname.c_str());
        }
        ImGui::SameLine(0.0f, 14.0f);
        auto setInputCfg = [&](InputConfig c) {
            inputConfig_ = c; lrRight_ = (c == InputConfig::RightMono); engine_->setInputConfig(c);
        };
        ImGui::TextColored(th.textDim, "Вход:");
        ImGui::SameLine();
        if (accentBtn("Л", inputConfig_ == InputConfig::LeftMono, ImVec2(28, bh))) setInputCfg(InputConfig::LeftMono);
        ImGui::SameLine();
        if (accentBtn("П", inputConfig_ == InputConfig::RightMono, ImVec2(28, bh))) setInputCfg(InputConfig::RightMono);
        ImGui::SameLine();
        if (accentBtn("Стерео", inputConfig_ == InputConfig::Stereo, ImVec2(64, bh))) setInputCfg(InputConfig::Stereo);

        ImGui::SameLine(0.0f, 14.0f);
        ImGui::TextColored(th.textDim, "ВХ");
        ImGui::SameLine();
        {
            const float inPeak = engine_->inputPeak().load();
            const float inDb = engine_->inputLevelDb().load();
            drawMeter(inPeak, inPeakHold_, inPeakHoldTime_, 120.0f);
            ImGui::SameLine();
            char db[24]; std::snprintf(db, sizeof(db), "%+.1f dB%s", inDb, inPeak >= 0.98f ? " CLIP" : "");
            ImGui::TextColored(inPeak >= 0.98f ? ImVec4(1,0.35f,0.35f,1) : th.textDim, "%s", db);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::SliderFloat("##gainin", &inputLevelDb_, -24.0f, 24.0f, "In %.0f")) engine_->setInputGainDb(inputLevelDb_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Усиление входа (dB)");

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(th.textDim, "ВЫХ");
        ImGui::SameLine();
        {
            const float outPeak = engine_->outputPeak().load();
            const float outDb = engine_->outputLevelDb().load();
            drawMeter(outPeak, outPeakHold_, outPeakHoldTime_, 120.0f);
            ImGui::SameLine();
            char db[24]; std::snprintf(db, sizeof(db), "%+.1f dB%s", outDb, outPeak >= 0.98f ? " CLIP" : "");
            ImGui::TextColored(outPeak >= 0.98f ? ImVec4(1,0.35f,0.35f,1) : th.textDim, "%s", db);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::SliderFloat("##gainout", &outputLevelDb_, -24.0f, 24.0f, "Out %.0f")) engine_->setOutputGainDb(outputLevelDb_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Усиление выхода (dB)");

        // Right group
        char cpuBuf[32];
        std::snprintf(cpuBuf, sizeof(cpuBuf), "ЦП %.0f%%",
                      static_cast<double>(std::clamp(engine_->loadPercent().load(), 0.0f, 100.0f)));
        {
            const float spX = ImGui::GetStyle().ItemSpacing.x;
            const float padX = ImGui::GetStyle().FramePadding.x * 2.0f;
            const float settingsW = ImGui::CalcTextSize("Настройки аудио").x + padX;
            const float gateW = 72.0f;
            const float bypassW = 68.0f;
            const float tunerW = 60.0f;
            const float engineW = 72.0f;
            const float totalW = gateW + bypassW + tunerW + ImGui::CalcTextSize(cpuBuf).x + settingsW + engineW + spX * 6.0f + 8.0f;
            const float visibleW = dispW * ImGui::GetIO().DisplayFramebufferScale.x;
            const float targetX = visibleW - totalW - ImGui::GetStyle().WindowPadding.x;
            ImGui::SameLine();
            ImGui::SetCursorPosX((std::max)(targetX, ImGui::GetCursorPosX()));
        }
        {
            const bool gated = gateOn_ && engine_->gateActive().load(std::memory_order_relaxed);
            std::string gateLabel = gated ? "Гейт (акт.)" : "Гейт";
            if (accentBtn(gateLabel.c_str(), gateOn_, ImVec2(90, bh))) {
                gateOn_ = !gateOn_;
                engine_->setGateEnabled(gateOn_);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Шумоподавитель: подавляет сигнал ниже порога в паузах");
        }
        ImGui::SameLine();
        if (accentBtn("Байпас", mode == AudioMode::Passthrough, ImVec2(68, bh))) {
            mode = (mode == AudioMode::Passthrough) ? AudioMode::Vst3Process : AudioMode::Passthrough;
            restart();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Обход VST3: чистый входной сигнал без обработки");
        ImGui::SameLine();
        if (accentBtn("Тюнер", tunerOn_, ImVec2(60, bh))) tunerOn_ = !tunerOn_;
        ImGui::SameLine();
        ImGui::TextUnformatted(cpuBuf);
        ImGui::SameLine();
        if (ImGui::Button("Настройки аудио", ImVec2(0, bh))) showAudioSettings_ = true;
        ImGui::SameLine();
        if (accentBtn("Движок", audioEngineOn_, ImVec2(72, bh))) {
            audioEngineOn_ = !audioEngineOn_;
            if (audioEngineOn_) restart();
            else engine_->stop();
        }
        ImGui::PopStyleVar();
        ImGui::End();
        // Recompute hide flag after menu/popup interactions this frame.
        g_shouldHidePlugin = showAudioSettings_ || showAbout_ || showSaveAs_ ||
                             ImGui::IsPopupOpen((const char*)nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        syncPluginWindowVisibility();

        // ---- Audio settings modal ----
        if (showAudioSettings_) {
            ImGui::SetNextWindowSize(ImVec2(520, 360), ImGuiCond_FirstUseEver);
            ImGui::Begin("Настройки аудио", &showAudioSettings_);
            static std::string outName, inName;
            if (ImGui::BeginCombo("Выход (мониторы / наушники)",
                                  outName.empty() ? "Системный выход (по умолчанию)"
                                                  : outName.c_str())) {
                if (ImGui::Selectable("Системный выход (по умолчанию)")) { outName.clear(); engine_->selectDevice(""); }
                for (const auto& d : engine_->enumerateDevices()) {
                    if (d.outputChannels == 0) continue;
                    if (ImGui::Selectable(d.name.c_str(), d.name == outName)) {
                        outName = d.name;
                        engine_->selectDevice(outName);
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::BeginCombo("Вход (гитара)",
                                  inName.empty() ? "Не выбран" : inName.c_str())) {
                if (ImGui::Selectable("Не выбран")) { inName.clear(); engine_->clearInputDevice(); }
                for (const auto& d : engine_->enumerateDevices()) {
                    if (d.inputChannels == 0) continue;
                    if (ImGui::Selectable(d.name.c_str(), d.name == inName)) {
                        inName = d.name;
                        engine_->selectInputDevice(inName);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::Separator();
            if (ImGui::Checkbox("Аудиодвижок", &audioEngineOn_)) {
                if (audioEngineOn_) restart();
                else engine_->stop();
            }
            ImGui::SameLine();
            {
                bool testTone = (mode == AudioMode::TestTone);
                if (ImGui::Checkbox("Тест-тон (проверка звука)", &testTone)) {
                    mode = testTone ? AudioMode::TestTone : AudioMode::Vst3Process;
                    restart();
                }
            }
            ImGui::Separator();
            ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_TextDisabled], "Параметры редактора (стойка)");
            if (ImGui::SliderInt("Обрезка редактора X", &g_editorCropX, 0, 900)) placePlugin();
            if (ImGui::SliderInt("Правый отступ редактора", &g_editorRightCrop, 0, 600)) placePlugin();
            if (ImGui::SliderInt("Ширина видимой стойки", &g_editorVisibleW, 300, 1200)) placePlugin();
            if (ImGui::SliderInt("Обрезка редактора Y", &g_editorCropY, 0, 200)) placePlugin();
            const char* rates[] = {"44100", "48000"};
            int ri = sampleRate == 44100 ? 0 : 1;
            if (ImGui::Combo("Частота дискретизации", &ri, rates, 2)) { sampleRate = ri == 0 ? 44100 : 48000; restart(); }
            const char* sizes[] = {"64", "128", "256", "512"};
            int bi = bufferSize == 64 ? 0 : bufferSize == 128 ? 1 : bufferSize == 256 ? 2 : 3;
            if (ImGui::Combo("Размер буфера", &bi, sizes, 4)) { bufferSize = bi == 0 ? 64 : bi == 1 ? 128 : bi == 2 ? 256 : 512; restart(); }
            ImGui::Separator();
            if (ImGui::Button("Перезапустить аудио")) restart();
            ImGui::SameLine();
            if (ImGui::Button("Закрыть")) showAudioSettings_ = false;
            ImGui::End();
        }

        // ---- Left_Browser (280px) ----
        if (browserVisible_) {
        ImGui::SetNextWindowPos(ImVec2(0, static_cast<float>(kTopHeight)));
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kLeftWidth),
                                        dispH - static_cast<float>(kTopHeight)));
        ImGui::Begin("##browser", nullptr,
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
        if (accentBtn("Пресеты", !componentsTab_ && !paramsTab_, ImVec2(72, 0))) {
            componentsTab_ = false; paramsTab_ = false;
        }
        ImGui::SameLine();
        if (accentBtn("Модули", componentsTab_, ImVec2(72, 0))) {
            componentsTab_ = true; paramsTab_ = false;
        }
        ImGui::SameLine();
        if (accentBtn("Параметры", paramsTab_, ImVec2(90, 0))) {
            paramsTab_ = true; componentsTab_ = false;
        }
        ImGui::Separator();
        if (componentsTab_) {
            ImGui::TextColored(th.textDim, "Модули / Типы FX");
            ImGui::Separator();
            // FX types from preset catalog (click to filter presets)
            const auto& fxTypes = catalog_.values(PresetDimension::Type);
            if (fxTypes.empty()) {
                ImGui::TextColored(th.textDim, "Каталог типов FX не загружен.");
            } else {
                for (const auto& tag : fxTypes) {
                    // count
                    std::size_t n = 0;
                    for (const auto& e : catalog_.entries()) {
                        for (const auto& tt : e.types) if (tt == tag) { ++n; break; }
                    }
                    const bool sel = (filters_.type == tag);
                    std::string label = tag + " (" + std::to_string(n) + ")";
                    if (sel) ImGui::PushStyleColor(ImGuiCol_Button, th.accentDim);
                    if (ImGui::Button(label.c_str(), ImVec2((kLeftWidth - 30.0f), 0))) {
                        filters_.type = sel ? "" : tag;
                        componentsTab_ = false;
                        paramsTab_ = false;
                    }
                    if (sel) ImGui::PopStyleColor();
                }
            }
            ImGui::Separator();
            ImGui::TextColored(th.textDim, "Компоненты (устройства)");
            for (const auto& [cat, names] : componentCatalog()) {
                (void)names;
                if (accentBtn(categoryDisplay(cat).c_str(), compCategory_ == cat, ImVec2(0, 0)))
                    compCategory_ = cat;
                ImGui::SameLine();
                if (ImGui::GetCursorPosX() > kLeftWidth - 90) ImGui::NewLine();
            }
            ImGui::NewLine();
            ImGui::Separator();
            auto drawTile = [&](const std::string& name, const char* section) {
                ImGui::PushID(section);
                ImGui::PushID(name.c_str());
                const bool pinned = pinnedComps_.count(name) > 0;
                if (pinned) ImGui::PushStyleColor(ImGuiCol_Button, th.accentDim);
                if (ImGui::Button(name.c_str(), ImVec2(118, 36))) {
                    if (pinned) pinnedComps_.erase(name);
                    else pinnedComps_.insert(name);
                    infoText_ = name + (pinned ? " откреплён." : " закреплён.");
                }
                if (pinned) ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", name.c_str());
                ImGui::PopID();
                ImGui::PopID();
                ImGui::SameLine();
            };
            if (!pinnedComps_.empty()) {
                ImGui::TextColored(th.textDim, "Закреплённые");
                for (const auto& n : pinnedComps_) drawTile(n, "pinned");
                ImGui::NewLine();
            }
            ImGui::TextColored(th.textDim, "%s", categoryDisplay(compCategory_).c_str());
            {
                const auto& tiles = componentCatalog().at(compCategory_);
                int col = 0;
                for (const auto& n : tiles) {
                    drawTile(n, "cat");
                    if (++col % 2 == 0) ImGui::NewLine();
                }
            }
            ImGui::NewLine();
        } else if (paramsTab_) {
            ImGui::TextColored(th.textDim, "Параметры");
            ImGui::PushItemWidth(static_cast<float>(kLeftWidth) - 56.0f);
            ImGui::InputTextWithHint("##paramsearch", "Поиск параметров...", paramSearch_, sizeof(paramSearch_));
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (accentBtn("Авто", paramCanAutomateOnly_, ImVec2(52, 0))) paramCanAutomateOnly_ = !paramCanAutomateOnly_;
            ImGui::SameLine();
            if (accentBtn("Изменённые", paramModifiedOnly_, ImVec2(64, 0))) paramModifiedOnly_ = !paramModifiedOnly_;
            const auto& cache = host_->parameterCache();
            ImGui::TextColored(th.textDim, "Параметры (%zu)", cache.size());
            std::string needle;
            for (int ci = 0; paramSearch_[ci] != '\0'; ++ci) {
                const char ch = paramSearch_[ci];
                needle.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            }
            std::vector<const ParamCacheEntry*> filtered;
            filtered.reserve(cache.size());
            for (const auto& e : cache) {
                if (paramCanAutomateOnly_ && !(e.flags & 1)) continue;
                if (!needle.empty()) {
                    std::string lt;
                    for (char ch : e.title)
                        lt.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
                    if (lt.find(needle) == std::string::npos) continue;
                }
                const double v = host_->getParameter(e.id);
                if (paramModifiedOnly_ && std::fabs(v - e.defaultNormalized) <= 1e-6) continue;
                filtered.push_back(&e);
            }
            ImGui::BeginChild("params", ImVec2(0, 230), false);
            if (scrollParamsToTop_) { ImGui::SetScrollY(0.0f); scrollParamsToTop_ = false; }
            if (filtered.empty()) {
                ImGui::TextColored(th.textDim, "Нет совпадений");
            } else {
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(filtered.size()));
                while (clipper.Step()) {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                        const auto& e = *filtered[static_cast<std::size_t>(row)];
                        const double v = host_->getParameter(e.id);
                        const bool modified = std::fabs(v - e.defaultNormalized) > 1e-6;
                        ImGui::PushID(static_cast<int>(e.id));
                        if (modified) {
                            ImGui::TextColored(th.accent, "●");
                            ImGui::SameLine();
                        }
                        float fv = static_cast<float>(v);
                        ImGui::PushItemWidth(120.0f);
                        if (ImGui::SliderFloat(e.title.c_str(), &fv, 0.0f, 1.0f, "")) {
                            applyParam(e.id, static_cast<double>(fv));
                        }
                        ImGui::PopItemWidth();
                        ImGui::SameLine();
                        ImGui::TextColored(th.textDim, "%s", host_->paramValueString(e.id).c_str());
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            ImGui::Separator();
            ImGui::TextColored(th.textDim, "Привязка по имени");
            ImGui::PushItemWidth(static_cast<float>(kLeftWidth) - 110.0f);
            ImGui::InputTextWithHint("##bindtitle", "Имя параметра...", bindTitle_, sizeof(bindTitle_));
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::Button("Привязать")) {
                std::uint32_t bid = 0;
                if (host_->findParamByTitle(bindTitle_, bid)) {
                    bool dup = false;
                    for (const auto& b : paramBindings_) dup = dup || (b == bindTitle_);
                    if (!dup) {
                        paramBindings_.push_back(bindTitle_);
                        saveBindings(paramBindings_);
                    }
                    bindResult_ = std::string("Привязано: ") + bindTitle_;
                } else {
                    bindResult_ = "Не найден в текущем пресете";
                }
            }
            if (!bindResult_.empty()) ImGui::TextWrapped("%s", bindResult_.c_str());
            int removeIdx = -1;
            for (int bi = 0; bi < static_cast<int>(paramBindings_.size()); ++bi) {
                const std::string& bt = paramBindings_[static_cast<std::size_t>(bi)];
                std::uint32_t bid = 0;
                ImGui::PushID(bt.c_str());
                if (host_->findParamByTitle(bt, bid)) {
                    float fv = static_cast<float>(host_->getParameter(bid));
                    ImGui::PushItemWidth(120.0f);
                    if (ImGui::SliderFloat(bt.c_str(), &fv, 0.0f, 1.0f, "")) {
                        applyParam(bid, static_cast<double>(fv));
                    }
                    ImGui::PopItemWidth();
                } else {
                    ImGui::TextColored(th.textDim, "%s (нет в пресете)", bt.c_str());
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) removeIdx = bi;
                ImGui::PopID();
            }
            if (removeIdx >= 0) {
                paramBindings_.erase(paramBindings_.begin() + removeIdx);
                saveBindings(paramBindings_);
            }
        } else {
            filters_.search = search_;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 3.0f));
            // Quick mode chips
            if (accentBtn("Все", presetQuickMode_ == 0, ImVec2(0,22))) presetQuickMode_ = 0; ImGui::SameLine();
            if (accentBtn("Избранное", presetQuickMode_ == 1, ImVec2(0,22))) presetQuickMode_ = 1; ImGui::SameLine();
            if (accentBtn("Мои", presetQuickMode_ == 2, ImVec2(0,22))) presetQuickMode_ = 2; ImGui::SameLine();
            if (accentBtn("Недавние", presetQuickMode_ == 3, ImVec2(0,22))) presetQuickMode_ = 3; ImGui::SameLine();
            const bool hasFilters = search_[0] != 0 || !filters_.instrument.empty() || !filters_.type.empty() || !filters_.amp.empty() || !filters_.genre.empty() || !filters_.character.empty() || !filters_.author.empty() || presetQuickMode_ != 0 || favFilter_ >= 0;
            if (hasFilters && ImGui::SmallButton("Сбросить")) { filters_ = PresetFilters{}; search_[0]=0; presetQuickMode_=0; favFilter_=-1; userContentOnly_=false; }

            // apply quick modes
            userContentOnly_ = (presetQuickMode_ == 2);
            auto shown = filteredShown();
            // quick mode filters on shown
            if (presetQuickMode_ == 1) {
                std::erase_if(shown, [&](const PresetEntry* e){ return favorites_.find(e->path) == favorites_.end(); });
            } else if (presetQuickMode_ == 3) {
                std::vector<const PresetEntry*> recent;
                for (const auto& rp : recentPresets_) {
                    for (auto* e : shown) if (e->path == rp) { recent.push_back(e); break; }
                }
                shown = recent;
            }
            ImGui::PushItemWidth(static_cast<float>(kLeftWidth) - 118.0f);
            ImGui::InputTextWithHint("##search", "Поиск пресетов...", search_, sizeof(search_));
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::Button("×", ImVec2(22, 0))) { search_[0] = 0; filters_.search.clear(); }
            ImGui::SameLine();
            ImGui::TextColored(th.textDim, "%zu", shown.size());

            if (presets_.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.42f, 1.0f));
                ImGui::TextWrapped("Пресеты .ngrr не найдены. Укажите папку Guitar Rig 7 Rack Presets.");
                ImGui::PopStyleColor();
                if (ImGui::Button("Указать папку пресетов (.ngrr)...", ImVec2(-1.0f, 0.0f))) {
                    std::string picked;
                    if (pickFolder(picked, L"Выберите папку с пресетами Guitar Rig 7 (.ngrr)")) {
                        auto scanned = NgrrLoader::scan(picked);
                        if (!scanned.empty()) {
                            presets_ = scanned;
                            filtered_ = presets_;
                            presetsDir_ = picked;
                            catalog_.load(AppPaths::assetPathStr("presets_db"), presets_);
                            std::string pick = presets_.front();
                            for (const auto& pp : presets_) {
                                const std::string n = std::filesystem::path(pp).stem().string();
                                if (n == "800 Clean" || n == "800 clean") { pick = pp; break; }
                            }
                            if (host_ && host_->loadPreset(pick)) {
                                currentPresetPath_ = pick;
                                currentPresetName_ = std::filesystem::path(pick).stem().string();
                                abA_ = currentPresetPath_;
                            }
                            saveHostState();
                            riglog::info(std::string("Presets folder picked by user: ") + picked + " count=" + std::to_string(presets_.size()));
                        } else {
                            riglog::warn(std::string("Picked folder has no .ngrr: ") + picked);
                            infoText_ = "В выбранной папке не найдено .ngrr пресетов.";
                        }
                    }
                }
                ImGui::TextColored(th.textDim, "Путь: %s", presetsDir_.empty() ? "(не задан)" : presetsDir_.c_str());
                ImGui::Separator();
            }

            {
                static const char* kFavNames[] = {"Fuchsia", "Purple", "Plum", "Cyan", "Mint", "Lime", "Warm Yellow", "Orange"};
                static const ImU32 kFavColors[] = {
                    IM_COL32(0xFF, 0x3F, 0xA4, 255), IM_COL32(0xB0, 0x7C, 0xFF, 255),
                    IM_COL32(0x9B, 0x7E, 0xC8, 255), IM_COL32(0x00, 0xD4, 0xFF, 255),
                    IM_COL32(0x2F, 0xE6, 0xA7, 255), IM_COL32(0xB6, 0xF0, 0x9C, 255),
                    IM_COL32(0xFF, 0xD1, 0x66, 255), IM_COL32(0xFF, 0x8C, 0x42, 255)};
                ImGui::TextColored(th.textDim, "Избранное");
                ImGui::SameLine();
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 2.0f));
                for (int fi = 0; fi < 8; ++fi) {
                    ImGui::PushID(fi);
                    if (favFilter_ == fi) ImGui::PushStyleColor(ImGuiCol_Button, th.accentDim);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kFavColors[fi]));
                    if (ImGui::SmallButton("●")) favFilter_ = (favFilter_ == fi ? -1 : fi);
                    ImGui::PopStyleColor();
                    if (favFilter_ == fi) ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kFavNames[fi]);
                    ImGui::PopID();
                    ImGui::SameLine();
                }
                ImGui::PopStyleVar();
                ImGui::NewLine();
            }

            auto tagCount = [&](PresetDimension dim, const std::string& tag) {
                std::size_t n = 0;
                for (const auto& e : catalog_.entries()) {
                    for (const auto& tt : e.tags(dim)) if (tt == tag) { ++n; break; }
                }
                return n;
            };

            // one-time diagnostic
            static bool filterSizesLogged = false;
            if (!filterSizesLogged) {
                filterSizesLogged = true;
                riglog::info("PresetCatalog UI tags: src=" + std::to_string(catalog_.values(PresetDimension::Instrument).size())
                    + " type=" + std::to_string(catalog_.values(PresetDimension::Type).size())
                    + " char=" + std::to_string(catalog_.values(PresetDimension::Character).size())
                    + " amp=" + std::to_string(catalog_.values(PresetDimension::Amp).size())
                    + " genre=" + std::to_string(catalog_.values(PresetDimension::Genre).size())
                    + " author=" + std::to_string(catalog_.values(PresetDimension::Author).size()));
            }

            struct FilterSection { const char* label; const char* id; PresetDimension dim; std::string* value; };
            FilterSection sections[] = {
                {"Источник входа", "##sec_src",  PresetDimension::Instrument, &filters_.instrument},
                {"Типы эффектов", "##sec_type", PresetDimension::Type,       &filters_.type},
                {"Характер",      "##sec_char", PresetDimension::Character,  &filters_.character},
                {"Усилители",     "##sec_amp",  PresetDimension::Amp,        &filters_.amp},
                {"Жанры",         "##sec_genre",PresetDimension::Genre,      &filters_.genre},
                {"Исполнители",   "##sec_auth", PresetDimension::Author,     &filters_.author},
            };
            static bool secOpen[6] = {false,false,false,false,false,false};
            // allow temporary programmatic open for smoke/screenshot
            static bool secOpenInit = false;
            if (!secOpenInit) {
                secOpenInit = true;
                if (smokeOpenAmps_) secOpen[3] = true; // Amplifiers
            }

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 3.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
            for (int si2 = 0; si2 < 6; ++si2) {
                auto& sec = sections[si2];
                const auto& tags = catalog_.values(sec.dim);
                std::string header = sec.label;
                if (!sec.value->empty()) header += "  [" + *sec.value + "]";
                header += "###catsec" + std::to_string(si2);

                ImGui::SetNextItemOpen(secOpen[si2], ImGuiCond_Always);
                const bool opened = ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding);
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                    // header clicked (not arrow toggle only) - handle ourselves
                }
                // Handle click on the whole header row ourselves for consistent accordion behavior.
                if (ImGui::IsItemClicked()) {
                    const bool ctrl = ImGui::GetIO().KeyCtrl;
                    const bool newState = !secOpen[si2];
                    if (!ctrl) { for (bool & b : secOpen) b = false; secOpen[si2] = newState; }
                    else { secOpen[si2] = newState; }
                }

                if (opened) {
                    const float availW = ImGui::GetContentRegionAvail().x;
                    if (tags.empty()) {
                        ImGui::TextColored(th.textDim, "(нет тегов — CSV не загружен)");
                    } else {
                        float xUsed = 0.0f;
                        for (size_t ti = 0; ti < tags.size(); ++ti) {
                            const auto& tag = tags[ti];
                            const bool selected = (*sec.value == tag);
                            const char* chipLabel = tag.c_str();
                            const ImVec2 textSize = ImGui::CalcTextSize(chipLabel);
                            const float chipW = textSize.x + ImGui::GetStyle().FramePadding.x * 2.0f + 2.0f;
                            if (xUsed > 0.0f && (xUsed + chipW) > availW) {
                                xUsed = 0.0f; // wrap
                            } else if (xUsed > 0.0f) {
                                ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x);
                            }

                            ImGui::PushID((int)(si2 * 1000 + (int)ti));
                            if (selected) {
                                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x31/255.0f, 0x82/255.0f, 0xCE/255.0f, 1.0f));
                                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x45/255.0f, 0x98/255.0f, 0xE2/255.0f, 1.0f));
                                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0x2B/255.0f, 0x6C/255.0f, 0xB0/255.0f, 1.0f));
                                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1,1,1,1));
                                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x31/255.0f, 0x82/255.0f, 0xCE/255.0f, 1.0f));
                            } else {
                                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0x24/255.0f, 0x26/255.0f, 0x2B/255.0f, 1.0f));
                                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0x2E/255.0f, 0x31/255.0f, 0x38/255.0f, 1.0f));
                                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0x31/255.0f, 0x82/255.0f, 0xCE/255.0f, 0.65f));
                                ImGui::PushStyleColor(ImGuiCol_Text, th.text);
                                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0x32/255.0f, 0x35/255.0f, 0x3C/255.0f, 1.0f));
                            }
                            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                            if (ImGui::Button(chipLabel)) {
                                if (selected) sec.value->clear(); else *sec.value = tag;
                            }
                            ImGui::PopStyleVar();
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("%s (%zu)", tag.c_str(), tagCount(sec.dim, tag));
                            }
                            ImGui::PopStyleColor(5);
                            ImGui::PopID();
                            xUsed += chipW + ImGui::GetStyle().ItemSpacing.x;
                        }
                        ImGui::Dummy(ImVec2(0, 2.0f));
                    }
                    ImGui::TreePop();
                }
            }
            ImGui::PopStyleVar(2);

            const char* sorts[] = {"По алфавиту (А -> Я)", "По алфавиту (Я -> А)", "Недавние (история открытий)", "Сначала избранные", "По усилителю / категории", "По автору"};
            const PresetSort sortMap[] = {PresetSort::AlphabeticalAsc, PresetSort::AlphabeticalDesc, PresetSort::Recent,
                                          PresetSort::FavoritesFirst, PresetSort::ByAmp, PresetSort::ByAuthor};
            int si = 0;
            for (int i = 0; i < 6; ++i) if (sortMap[i] == sort_) si = i;
            ImGui::SetNextItemWidth(static_cast<float>(kLeftWidth) - 20.0f);
            if (ImGui::Combo("##sort", &si, sorts, 6)) sort_ = sortMap[si];
            ImGui::SameLine();
            if (accentBtn("Мои", userContentOnly_, ImVec2(56, 0))) userContentOnly_ = !userContentOnly_;
            ImGui::SameLine();
            if (ImGui::Button("Сбросить")) {
                filters_ = PresetFilters{};
                search_[0] = 0;
                favFilter_ = -1;
                userContentOnly_ = false;
            }

            ImGui::PopStyleVar();
            {
                GR7NativeApi api(*host_);
                if (!currentPresetPath_.empty() &&
                    !api.hasCachedState(currentPresetPath_)) {
                    if (accentBtn("Загрузить через полный вид NI",
                                  true, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
                        niFull_ = true;
                        g_niFull = true;
                        autoRack_ = true;
                        autoBaselineInit_ = false;
                        autoPending_ = false;
                        placePlugin();
                        presetStatus_ = "Полный вид NI открыт: кликните пресет в браузере NI, он закэшируется автоматически";
                    }
                }
            }
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 4.0f));
            ImGui::BeginChild("presets", ImVec2(0, -54.0f * uiScale_), false);
            {
                static const char* kFavNamesCtx[] = {"Fuchsia", "Purple", "Plum", "Cyan", "Mint", "Lime", "Warm Yellow", "Orange"};
                // keyboard navigation
                if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
                    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) presetListSelected_ = (std::min)(presetListSelected_ + 1, (int)shown.size() - 1);
                    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) presetListSelected_ = (std::max)(presetListSelected_ - 1, 0);
                    if (ImGui::IsKeyPressed(ImGuiKey_Enter) && presetListSelected_ >= 0 && presetListSelected_ < (int)shown.size()) {
                        const auto* pe = shown[(size_t)presetListSelected_];
                        if (bus_) bus_->presetLoad(pe->path, busH); else loadPresetByPath(pe->path);
                    }
                }
                for (int idx = 0; idx < (int)shown.size(); ++idx) {
                    const auto* e = shown[(size_t)idx];
                    ImGui::PushID(e->path.c_str());
                    const bool isFav = favorites_.count(e->path) > 0;
                    if (ImGui::SmallButton(isFav ? "*" : "o")) {
                        if (isFav) favorites_.erase(e->path); else favorites_[e->path] = 4;
                        saveFavorites(favorites_);
                    }
                    ImGui::SameLine();
                    const bool active = (e->name == currentPresetName_) || (presetListSelected_ == idx);
                    if (active) ImGui::PushStyleColor(ImGuiCol_Header, th.accentDim);
                    const bool clicked = ImGui::Selectable(e->name.c_str(), active);
                    const ImVec2 rmin = ImGui::GetItemRectMin();
                    const ImVec2 rmax = ImGui::GetItemRectMax();
                    if (e->name == currentPresetName_) {
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(rmin.x, rmin.y + 2.0f), ImVec2(rmin.x + 3.0f, rmax.y - 2.0f),
                            ImGui::ColorConvertFloat4ToU32(th.accent), 2.0f);
                    }
                    if (active) ImGui::PopStyleColor();
                    if (ImGui::BeginPopupContextItem("presetCtx")) {
                        for (int fi = 0; fi < 8; ++fi) {
                            auto fit = favorites_.find(e->path);
                            const bool has = fit != favorites_.end() && fit->second == fi;
                            if (ImGui::MenuItem(kFavNamesCtx[fi], nullptr, has)) {
                                if (has) favorites_.erase(e->path); else favorites_[e->path] = fi;
                                saveFavorites(favorites_);
                            }
                        }
                        ImGui::EndPopup();
                    }
                    if (clicked) { presetListSelected_ = idx; if (bus_) bus_->presetLoad(e->path, busH); else loadPresetByPath(e->path); }
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::Separator();
            if (!presetStatus_.empty()) {
                ImGui::TextColored(th.textDim, "%s", presetStatus_.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", presetStatus_.c_str());
            }
        }
        ImGui::End();
        }

        // ---- Right panel: WidgetManager (modular tiles) ----
        {
            const float centerW2 = dispW - static_cast<float>(g_leftWidth);
            const float dpiS = editorDpiScale();
            const float visibleWScaled = static_cast<float>(g_editorVisibleW) * dpiS;
            float contW2 = niFull_ ? centerW2
                                   : (std::min)(centerW2, visibleWScaled);
            const bool wantPanel = showRightWidgets_ && !niFull_;
            if (wantPanel) {
                const float minPanelW = 340.0f;
                if (centerW2 - contW2 < minPanelW) contW2 = (std::max)(280.0f, centerW2 - minPanelW);
            } else if (!niFull_) {
                contW2 = centerW2;
            }
            const float panelX = static_cast<float>(g_leftWidth) + contW2;
            const float panelW = dispW - panelX;
            if (wantPanel && panelW > 200.0f) {
                ImGui::SetNextWindowPos(ImVec2(panelX, static_cast<float>(kTopHeight)));
                ImGui::SetNextWindowSize(ImVec2(panelW, dispH - static_cast<float>(kTopHeight)));
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0x1A/255.f,0x1B/255.f,0x1E/255.f,1.0f));
                ImGui::Begin("##quickpanel", nullptr,
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
                // Enable visualizer tap only when widget is visible.
                if (engine_) {
                    auto* vw = widgets_.find("audio_visualizer");
                    const bool vizOn = (vw && vw->visible);
                    engine_->setVisualizerTapEnabled(vizOn, vw ? vw->getInt("source", 1) : 1);
                }
                if (frameNo >= 3) {
                    widgets_.render(panelW);
                }
                ImGui::End();
                ImGui::PopStyleColor();
            }
        }
        if (showSaveAs_) {
            ImGui::OpenPopup("Save As");
            if (ImGui::BeginPopupModal("Save As", &showSaveAs_, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::InputText("Preset name", saveAsName_, sizeof(saveAsName_));
                if (ImGui::Button("OK")) {
                    std::string fname = saveAsName_;
                    if (!fname.empty()) {
                        if (!fname.ends_with(".ngrr")) fname += ".ngrr";
                        std::string out;
                        // Copy source ngrr as container, then bind and capture current rack state.
                        if (copyPresetToUser(currentPresetPath_, fname, out)) {
                            bool known = false;
                            for (const auto& pp : presets_) known = known || (pp == out);
                            if (!known) {
                                presets_.push_back(out);
                                catalog_.load(AppPaths::assetPathStr("presets_db"), presets_);
                            }
                            currentPresetPath_ = out;
                            currentPresetName_ = std::filesystem::path(out).stem().string();
                            if (bus_) bus_->presetCapture(busH); else captureCurrentState();
                            presetSaved_ = true;
                            presetModified_ = false;
                            presetStatus_ = "Пресет сохранён как " + currentPresetName_;
                        }
                    }
                    showSaveAs_ = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) {
                    showSaveAs_ = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
        if (showAbout_) {
            ImGui::OpenPopup("About");
            if (ImGui::BeginPopupModal("About", &showAbout_, ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::Text("rig pk host");
                ImGui::TextWrapped("C++20 Dear ImGui host for the Guitar Rig 7 VST3 plug-in (embedded editor).");
                ImGui::TextWrapped("Presets and components are provided by the embedded plug-in; Guitar Rig is a trademark of Native Instruments.");
                if (ImGui::Button("Close")) {
                    showAbout_ = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }

        // The plugin child HWND owns the center area below the preset bar.
        D3D11_VIEWPORT vp{};
        vp.Width = ImGui::GetIO().DisplaySize.x;
        vp.Height = ImGui::GetIO().DisplaySize.y;
        g_ctx->RSSetViewports(1, &vp);
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        const float clear[4] = {0x12 / 255.0f, 0x13 / 255.0f, 0x16 / 255.0f, 1.0f};
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui::Render();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if (g_swap) g_swap->Present(1, 0);
        ++frameNo;
    }
}

MainWindow::~MainWindow() {
    tunerThreadStop_.store(true);
    if (tunerThread_.joinable()) tunerThread_.join();
    if (net_) net_->stop();
    if (bt_) bt_->stop();
    if (g_child) { g_child = nullptr; pluginHwnd_ = nullptr; }
    if (g_imguiReady) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imguiReady = false;
    }
    cleanupD3D();
}


