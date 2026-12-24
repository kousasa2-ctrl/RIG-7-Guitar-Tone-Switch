#include "AppPaths.h"
#include "vst3/GR7NativeApi.h"

#include "vst3/Vst3Host.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string_view>

#include <windows.h>
#include <psapi.h>

#pragma comment(lib, "psapi.lib")

namespace {

std::string sanitizeStem(const std::string& stem) {
    std::string out = stem;
    for (char& c : out) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                        (c >= 'a' && c <= 'z') || c == '-' || c == '_';
        if (!ok) c = '_';
    }
    return out;
}

std::uint64_t fnv1a(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::filesystem::path presetStatesDir() {
    return AppPaths::assetPath("preset_states");
}

std::string moduleGroupKey(const std::string& title) {
    // Dynamic parameter titles are typically "<Module> <Param>" or
    // "<Module>: <Param>"; group by everything before ':'/' - ' when present.
    const auto colon = title.find(':');
    if (colon != std::string::npos && colon > 0) return title.substr(0, colon);
    const auto dash = title.find(" - ");
    if (dash != std::string::npos && dash > 0) return title.substr(0, dash);
    const auto sp = title.find(' ');
    if (sp != std::string::npos && sp > 0) return title.substr(0, sp);
    return title;
}

HMODULE findLoadedModule(const std::string& modulePath) {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods,
                            static_cast<DWORD>(sizeof(mods)), &needed))
        return nullptr;
    const std::string leaf = std::filesystem::path(modulePath).filename().string();
    const DWORD count = (std::min)(needed / static_cast<DWORD>(sizeof(HMODULE)),
                                   static_cast<DWORD>(sizeof(mods) / sizeof(HMODULE)));
    for (DWORD i = 0; i < count; ++i) {
        wchar_t name[MAX_PATH]{};
        if (!GetModuleFileNameExW(GetCurrentProcess(), mods[i], name, MAX_PATH))
            continue;
        std::string full = std::filesystem::path(name).string();
        std::string fullLeaf = std::filesystem::path(full).filename().string();
        if (fullLeaf == leaf && full.size() >= modulePath.size() &&
            full.compare(full.size() - modulePath.size(), modulePath.size(), modulePath) == 0)
            return mods[i];
        if (fullLeaf == leaf) return mods[i];
    }
    return nullptr;
}

// Scans the .text section of a loaded module for a byte pattern.
// Returns true only when exactly one match exists.
bool scanPatternOnce(HMODULE mod, const unsigned char* pattern, std::size_t len,
                     std::uintptr_t& rvaOut) {
    const auto* base = reinterpret_cast<const unsigned char*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (std::memcmp(sec->Name, ".text", 5) != 0) continue;
        const std::size_t size = sec->Misc.VirtualSize;
        if (size < len) return false;
        const unsigned char* begin = base + sec->VirtualAddress;
        std::size_t matches = 0;
        std::size_t foundAt = 0;
        for (std::size_t off = 0; off + len <= size; ++off) {
            if (std::memcmp(begin + off, pattern, len) == 0) {
                ++matches;
                foundAt = off;
                if (matches > 1) return false;
            }
        }
        if (matches != 1) return false;
        rvaOut = static_cast<std::uintptr_t>(sec->VirtualAddress + foundAt);
        return true;
    }
    return false;
}

// AOB anchors captured from the analyzed Guitar Rig 7.vst3 build
// (image base 0x180000000): function prologues incl. distinctive
// stack-frame sizes and the -2 frame cookie store.
const unsigned char kEngineSetStatePattern[] = {
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56,
    0x57, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00,
    0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00,
    0x00, 0x48, 0xC7, 0x45, 0xF8, 0xFE, 0xFF, 0xFF,
    0xFF, 0x45, 0x88, 0xC6, 0x41, 0x89, 0xD7, 0x48,
    0x89, 0xCF, 0x89, 0x55, 0xA8, 0x48, 0xC7, 0x45,
    0xB8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x45,
    0xA8, 0x48, 0x89, 0x45, 0xC0};
const unsigned char kRackRepositoryPattern[] = {
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
    0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA8,
    0x04, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80,
    0x00, 0x00, 0x00, 0x44, 0x0F, 0x29, 0x85, 0x10,
    0x04, 0x00, 0x00};

// ------------------------------------------------------------- .ngrr -> -in-
// Pure host-side converter (Branch A, verified against NI's own reader):
// the .ngrr DSIN id=109 node stores the LMX-wrapped preset XML in plain
// form; transplanting it into a template -in- stream's "zlibprst" chunk
// produces a state NI accepts via IComponent::setState. Other chunks are
// copied byte-for-byte; the new prst payload is emitted as zlib stored
// blocks (valid zlib stream, no compressor dependency).

bool readU32(const std::string& d, std::size_t off, std::uint32_t& out) {
    if (off + 4 > d.size()) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(d.data() + off);
    out = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
          (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    return true;
}
bool readU64(const std::string& d, std::size_t off, std::uint64_t& out) {
    std::uint32_t lo = 0, hi = 0;
    if (!readU32(d, off, lo) || !readU32(d, off + 4, hi)) return false;
    out = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
    return true;
}
void appendU32(std::string& s, std::uint32_t v) {
    s += static_cast<char>(v & 0xFF);
    s += static_cast<char>((v >> 8) & 0xFF);
    s += static_cast<char>((v >> 16) & 0xFF);
    s += static_cast<char>((v >> 24) & 0xFF);
}
void appendU16(std::string& s, std::uint16_t v) {
    s += static_cast<char>(v & 0xFF);
    s += static_cast<char>((v >> 8) & 0xFF);
}

std::uint32_t adler32Of(const std::string& data) {
    std::uint32_t a = 1, b = 0;
    for (unsigned char c : data) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

// zlib stream with a single fixed-Huffman literal-only deflate block.
// Verified: NI's chunk reader rejects stored blocks in the headless
// component path but accepts ordinary compressed blocks (its own
// captures use dynamic Huffman, 78 da). Literal-only fixed Huffman is
// a valid deflate stream any inflater accepts, at ~12% expansion.
std::string zlibDeflateLiteral(const std::string& data) {
    std::string out;
    out += static_cast<char>(0x78);
    out += static_cast<char>(0xDA);
    std::uint32_t bitBuffer = 0;
    int bitCount = 0;
    auto putBits = [&](std::uint32_t value, int count) {
        bitBuffer |= value << bitCount;
        bitCount += count;
        while (bitCount >= 8) {
            out += static_cast<char>(bitBuffer & 0xFF);
            bitBuffer >>= 8;
            bitCount -= 8;
        }
    };
    // Huffman codes are packed most-significant-bit first, unlike the
    // LSB-first block header: reverse each code before emitting.
    auto reverseBits = [](std::uint32_t value, int count) {
        std::uint32_t rev = 0;
        for (int i = 0; i < count; ++i) {
            rev = (rev << 1) | (value & 1u);
            value >>= 1;
        }
        return rev;
    };
    putBits(1, 1);  // BFINAL
    putBits(1, 2);  // BTYPE = 01 (fixed Huffman), bits written LSB-first
    for (unsigned char byte : data) {
        if (byte < 144) {
            putBits(reverseBits(0x30 + byte, 8), 8);
        } else {
            putBits(reverseBits(0x190 + (byte - 144), 9), 9);
        }
    }
    putBits(0, 7);  // end-of-block symbol 256 (palindromic, no reverse needed)
    if (bitCount > 0) out += static_cast<char>(bitBuffer & 0xFF);
    const std::uint32_t adler = adler32Of(data);
    out += static_cast<char>((adler >> 24) & 0xFF);
    out += static_cast<char>((adler >> 16) & 0xFF);
    out += static_cast<char>((adler >> 8) & 0xFF);
    out += static_cast<char>(adler & 0xFF);
    return out;
}

struct HsinInfo {
    std::string_view payload;
    std::uint32_t childCount = 0;
};

bool parseHsin(const std::string& d, std::size_t off, std::size_t limitEnd,
               std::vector<HsinInfo>& nodes, std::size_t& segEndOut, int depth) {
    if (depth > 16 || off + 48 > d.size()) return false;
    std::uint64_t len = 0, dseg = 0;
    if (!readU64(d, off, len) || !readU64(d, off + 40, dseg)) return false;
    if (d.compare(off + 12, 4, "hsin") != 0) return false;
    if (dseg < 8 || off + 48 + dseg > d.size()) return false;
    HsinInfo info;
    info.payload = std::string_view(d.data() + off + 48, static_cast<std::size_t>(dseg - 8));
    if (!readU32(d, off + 48 + static_cast<std::size_t>(dseg - 8) + 4, info.childCount))
        return false;
    nodes.push_back(info);
    const std::size_t segEnd = (std::min)(off + static_cast<std::size_t>(len), limitEnd);
    segEndOut = segEnd;
    std::size_t cur = off + 48 + static_cast<std::size_t>(dseg);
    if (cur < segEnd) {
        if (segEnd - cur < 12) return true;
        cur += 12;  // unknown tag between header segment and children
    }
    for (std::uint32_t i = 0; i < info.childCount; ++i) {
        if (cur >= segEnd) break;
        if (d.compare(cur + 12, 4, "hsin") != 0 &&
            cur + 28 <= d.size() && d.compare(cur + 24, 4, "hsin") == 0)
            cur += 12;  // 12-byte trailer between sibling segments
        std::size_t childEnd = cur;
        if (!parseHsin(d, cur, segEnd, nodes, childEnd, depth + 1)) return false;
        cur = childEnd;
    }
    return true;
}

struct DsinInfo {
    std::uint32_t id = 0;
    std::string data;
};

void collectDsin(std::string_view s, std::vector<DsinInfo>& out, int depth) {
    if (s.size() < 20 || depth > 32) return;
    std::string buf(s);
    std::uint32_t id = 0, unk = 0;
    if (!readU32(buf, 4, id) || !readU32(buf, 8, unk)) return;
    (void)unk;
    if (id == 1) {
        out.push_back(DsinInfo{id, std::string(s.substr(12))});
        return;
    }
    std::uint64_t nxt = 0;
    if (!readU64(buf, 12, nxt)) return;
    const std::string_view rest = s.substr(20);
    const long long dataLen = static_cast<long long>(rest.size()) + 8 -
                              static_cast<long long>(nxt);
    if (dataLen < 0 || static_cast<std::size_t>(dataLen) > rest.size()) {
        out.push_back(DsinInfo{id, std::string(rest)});
        return;
    }
    const std::string_view child = rest.substr(0, rest.size() - static_cast<std::size_t>(dataLen));
    const std::string_view data = rest.substr(rest.size() - static_cast<std::size_t>(dataLen));
    out.push_back(DsinInfo{id, std::string(data)});
    collectDsin(child, out, depth + 1);
}

bool readFileBytes(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool extractLmxPayload(const std::string& ngrrBytes, std::string& outLmx) {
    std::vector<HsinInfo> nodes;
    std::size_t segEnd = 0;
    if (!parseHsin(ngrrBytes, 0, ngrrBytes.size(), nodes, segEnd, 0)) return false;
    for (const auto& node : nodes) {
        if (node.payload.substr(0, 4) != "DSIN") continue;
        std::vector<DsinInfo> dsins;
        collectDsin(node.payload, dsins, 0);
        for (const auto& dn : dsins) {
            if (dn.id != 109) continue;
            const std::size_t at = dn.data.find(" LMX");
            if (at == std::string::npos) continue;
            std::uint32_t xmlLen = 0;
            if (!readU32(dn.data, at + 8, xmlLen)) continue;
            if (at + 12 + xmlLen > dn.data.size()) continue;
            if (dn.data.compare(at + 12, 5, "<?xml") != 0) continue;
            outLmx = dn.data.substr(at, 12 + xmlLen);
            return true;
        }
    }
    return false;
}

struct StateChunkInfo {
    std::uint32_t kind = 0;
    std::string storedName;   // as in file (reversed spelling)
    std::string compBytes;    // compressed payload slice
    std::uint32_t uncompLen = 0;
};

bool parseStateChunks(const std::string& bytes, std::vector<StateChunkInfo>& chunks) {
    if (bytes.size() < 60 || bytes.compare(0, 4, "-in-") != 0) return false;
    const std::string expectedClass = "#NI#CS#Document##NI#SoundShell#Sound#";
    if (bytes.compare(8, expectedClass.size(), expectedClass) != 0) return false;
    std::size_t off = 60;
    while (off + 24 <= bytes.size()) {
        if (bytes.compare(off, 4, "atad") != 0) return false;
        StateChunkInfo chunk;
        if (!readU32(bytes, off + 4, chunk.kind)) return false;
        chunk.storedName = bytes.substr(off + 8, 8);
        std::uint32_t compLen = 0;
        if (!readU32(bytes, off + 16, compLen) || !readU32(bytes, off + 20, chunk.uncompLen))
            return false;
        if (off + 24 + compLen > bytes.size()) return false;
        chunk.compBytes = bytes.substr(off + 24, compLen);
        chunks.push_back(std::move(chunk));
        off += 24 + compLen;
    }
    return off == bytes.size() && !chunks.empty();
}

std::string reversedName(const std::string& stored) {
    return std::string(stored.rbegin(), stored.rend());
}

bool findTemplateBytes(Vst3Host& host, std::string& outBytes) {
    std::vector<std::filesystem::path> candidates;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(presetStatesDir(), ec)) {
        if (entry.path().extension() == ".vst3state") candidates.push_back(entry.path());
    }
    std::sort(candidates.begin(), candidates.end());
    for (const auto& path : candidates) {
        std::string bytes;
        if (!readFileBytes(path, bytes)) continue;
        std::vector<StateChunkInfo> chunks;
        if (!parseStateChunks(bytes, chunks)) continue;
        bool hasPrst = false;
        for (const auto& c : chunks)
            if (reversedName(c.storedName) == "zlibprst") hasPrst = true;
        if (hasPrst) {
            outBytes = std::move(bytes);
            return true;
        }
    }
    // No cache yet: snapshot the live component as the template.
    const std::filesystem::path tmp = presetStatesDir() / ".template_tmp.vst3state";
    if (!host.saveSessionState(tmp.string())) return false;
    const bool ok = readFileBytes(tmp, outBytes);
    std::filesystem::remove(tmp, ec);
    return ok;
}

}  // namespace

std::string GR7NativeApi::stateCachePathFor(const std::filesystem::path& ngrrPath) const {
    const std::string full = ngrrPath.string();
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(fnv1a(full)));
    std::error_code ec;
    std::filesystem::create_directories(presetStatesDir(), ec);
    return (presetStatesDir() / (sanitizeStem(ngrrPath.stem().string()) + "_" + buf + ".vst3state")).string();
}

bool GR7NativeApi::hasCachedState(const std::filesystem::path& ngrrPath) const {
    std::error_code ec;
    return std::filesystem::exists(stateCachePathFor(ngrrPath), ec);
}

bool GR7NativeApi::captureStateForPreset(const std::filesystem::path& ngrrPath) {
    return host_.saveSessionState(stateCachePathFor(ngrrPath));
}

bool GR7NativeApi::assembleStateFromNgrr(const std::filesystem::path& ngrrPath,
                                         const std::string& templateStateBytes,
                                         std::string& outStateBytes) {
    std::string ngrrBytes;
    if (!readFileBytes(ngrrPath, ngrrBytes)) return false;
    std::string lmx;
    if (!extractLmxPayload(ngrrBytes, lmx)) return false;
    std::vector<StateChunkInfo> chunks;
    if (!parseStateChunks(templateStateBytes, chunks)) return false;

    bool replaced = false;
    std::string out = templateStateBytes.substr(0, 60);  // -in- header verbatim
    for (const auto& chunk : chunks) {
        const bool isPrst = reversedName(chunk.storedName) == "zlibprst";
        std::string comp;
        std::uint32_t uncompLen = chunk.uncompLen;
        if (isPrst) {
            if (replaced) return false;
            replaced = true;
            comp = zlibDeflateLiteral(lmx);
            uncompLen = static_cast<std::uint32_t>(lmx.size());
        } else {
            comp = chunk.compBytes;  // copied byte-for-byte from the template
        }
        out += "atad";
        appendU32(out, chunk.kind);
        out += chunk.storedName;
        appendU32(out, static_cast<std::uint32_t>(comp.size()));
        appendU32(out, uncompLen);
        out += comp;
    }
    if (!replaced) return false;
    outStateBytes = std::move(out);
    return true;
}

bool GR7NativeApi::ensurePresetCached(const std::filesystem::path& ngrrPath) {
    if (hasCachedState(ngrrPath)) return true;
    std::string templateBytes;
    if (!findTemplateBytes(host_, templateBytes)) return false;
    std::string assembled;
    if (!assembleStateFromNgrr(ngrrPath, templateBytes, assembled)) return false;
    std::ofstream out(stateCachePathFor(ngrrPath), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(assembled.data(), static_cast<std::streamsize>(assembled.size()));
    return static_cast<bool>(out);
}

bool GR7NativeApi::loadPresetFromFile(const std::filesystem::path& ngrrPath) {
    const std::string path = ngrrPath.string();
    if (path.empty()) return false;
    if (hasCachedState(ngrrPath)) {
        return host_.loadSessionState(stateCachePathFor(ngrrPath));
    }
    // Branch A: assemble the -in- stream host-side and load it through
    // the public VST3 contracts (setState + setComponentState).
    if (ensurePresetCached(ngrrPath)) {
        return host_.loadSessionState(stateCachePathFor(ngrrPath));
    }
    // Fallbacks: raw parameter load + best-effort editor drop.
    if (!host_.loadPreset(path)) return false;
    host_.loadPresetViaDrop(path, false);
    return true;
}

std::vector<ParamValueInfo> GR7NativeApi::getParameterList() const {
    std::vector<ParamValueInfo> out;
    for (const auto& e : host_.parameterCache()) {
        if (e.id < 17 || e.id > 260) continue;
        ParamValueInfo info;
        info.id = e.id;
        info.title = e.title;
        info.value = host_.getParameter(e.id);
        info.valueString = host_.paramValueString(e.id);
        info.unitId = e.unitId;
        out.push_back(std::move(info));
    }
    return out;
}

bool GR7NativeApi::componentSignature(std::uint64_t& hashOut, std::size_t& countOut) const {
    return host_.componentParamSignature(hashOut, countOut);
}

bool GR7NativeApi::sessionInfo(std::size_t& sizeOut, std::uint64_t& hashOut) const {
    return host_.sessionStateInfo(sizeOut, hashOut);
}

std::vector<RackModuleInfo> GR7NativeApi::getCurrentRackModules() const {
    std::vector<RackModuleInfo> out;
    // NI reports dynamic parameters with placeholder titles ("P018", ...)
    // and unitId 0, so module names/groups cannot be derived from the
    // public parameter list. Only group when real titles are present.
    bool anyRealTitle = false;
    for (const auto& e : host_.parameterCache()) {
        if (e.id < 17 || e.id > 256) continue;
        bool placeholder = !e.title.empty() && e.title[0] == 'P';
        if (placeholder) {
            for (std::size_t i = 1; i < e.title.size(); ++i) {
                if (e.title[i] < '0' || e.title[i] > '9') { placeholder = false; break; }
            }
        }
        if (!placeholder) { anyRealTitle = true; break; }
    }
    if (!anyRealTitle) return out;
    std::map<std::string, std::size_t> byKey;
    auto isPlaceholder = [](const std::string& t) {
        if (t.size() < 2 || t[0] != 'P') return false;
        for (std::size_t i = 1; i < t.size(); ++i)
            if (t[i] < '0' || t[i] > '9') return false;
        return true;
    };
    for (const auto& e : host_.parameterCache()) {
        if (e.id < 17 || e.id > 256) continue;
        if (isPlaceholder(e.title)) continue;
        // VST3 units group a component's parameters; fall back to the
        // title prefix when the plug-in reports no unit for a parameter.
        const std::string key = e.unitId != 0
            ? ("unit:" + std::to_string(e.unitId))
            : ("title:" + moduleGroupKey(e.title));
        auto it = byKey.find(key);
        if (it == byKey.end()) {
            RackModuleInfo m;
            m.name = moduleGroupKey(e.title);
            m.slotIndex = static_cast<int>(out.size());
            m.paramIdMin = e.id;
            m.paramIdMax = e.id;
            byKey[key] = out.size();
            out.push_back(std::move(m));
        } else {
            auto& m = out[it->second];
            m.paramIdMin = (std::min)(m.paramIdMin, e.id);
            m.paramIdMax = (std::max)(m.paramIdMax, e.id);
        }
    }
    return out;
}

bool GR7NativeApi::addModule(const std::string& moduleName, int slotIndex) {
    (void)moduleName;
    (void)slotIndex;
    return false;
}

bool GR7NativeApi::removeModule(int slotIndex) {
    (void)slotIndex;
    return false;
}

bool GR7NativeApi::setModuleBypass(int slotIndex, bool bypass) {
    (void)slotIndex;
    (void)bypass;
    return false;
}

bool GR7NativeApi::isSupportedBuild() const {
    const std::string p = host_.loadedModulePath();
    if (p.find("Guitar Rig 7.vst3") == std::string::npos) return false;
    std::uintptr_t engineRva = 0, repoRva = 0;
    return verifyBuildAnchors(engineRva, repoRva);
}

bool GR7NativeApi::verifyBuildAnchors(std::uintptr_t& engineSetStateRva,
                                      std::uintptr_t& rackRepositoryRva) const {
    engineSetStateRva = 0;
    rackRepositoryRva = 0;
    const HMODULE mod = findLoadedModule(host_.loadedModulePath());
    if (!mod) return false;
    const bool a = scanPatternOnce(mod, kEngineSetStatePattern,
                                   sizeof(kEngineSetStatePattern), engineSetStateRva);
    const bool b = scanPatternOnce(mod, kRackRepositoryPattern,
                                   sizeof(kRackRepositoryPattern), rackRepositoryRva);
    return a && b;
}
