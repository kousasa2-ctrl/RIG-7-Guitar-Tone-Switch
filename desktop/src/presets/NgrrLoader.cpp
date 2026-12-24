#include "presets/NgrrLoader.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <system_error>

std::vector<std::string> NgrrLoader::scan(const std::string& directory) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(directory, ec)) {
        if (e.is_regular_file(ec) && e.path().extension() == ".ngrr") {
            out.push_back(e.path().string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool NgrrLoader::read(const std::string& path, std::vector<char>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty();
}


bool NgrrLoader::extractState(const std::string& path, std::vector<char>& out) {
    if (!read(path, out)) return false;
    if (out.size() >= 16) {
        std::uint32_t declared = 0;
        std::memcpy(&declared, out.data(), 4);
        const bool sizeOk = declared == static_cast<std::uint32_t>(out.size());
        const bool hsinOk = std::memcmp(out.data() + 12, "hsin", 4) == 0;
        if (sizeOk && hsinOk) return true;  // NI state stream = whole .ngrr file
    }
    // Fallback: legacy Python implementation feeds the raw file as well.
    return !out.empty();
}

namespace {
bool skipSpace(const std::vector<char>& b, std::size_t& p) {
    while (p < b.size() && (b[p] == ' ' || b[p] == '\r' || b[p] == '\n' || b[p] == '\t')) ++p;
    return p < b.size();
}

bool readAttr(const std::vector<char>& b, std::size_t& p, const char* name, std::string& value) {
    const std::size_t save = p;
    const std::size_t n = std::strlen(name);
    if (p + n > b.size() || std::memcmp(b.data() + p, name, n) != 0) return false;
    p += n;
    if (p >= b.size() || b[p] != '=') { p = save; return false; }
    ++p;
    skipSpace(b, p);
    if (p >= b.size() || (b[p] != '"' && b[p] != '\'')) { p = save; return false; }
    const char quote = b[p++];
    const std::size_t start = p;
    while (p < b.size() && b[p] != quote) ++p;
    if (p >= b.size()) { p = save; return false; }
    value.assign(b.data() + start, p - start);
    ++p;
    return true;
}
}  // namespace

std::vector<NgrrLoader::Param> NgrrLoader::extractParameters(const std::string& path) {
    std::vector<char> b;
    std::vector<Param> out;
    if (!read(path, b)) return out;
    const std::string tag = "<parameter";
    std::size_t p = 0;
    while (true) {
        p = b.empty() ? std::string::npos : static_cast<std::size_t>(
            std::search(b.begin() + static_cast<std::ptrdiff_t>(p), b.end(),
                        tag.begin(), tag.end()) - b.begin());
        if (p == std::string::npos || p >= b.size()) break;
        p += tag.size();
        std::string id, name, value;
        bool gotId = false, gotValue = false;
        for (;;) {
            skipSpace(b, p);
            if (p >= b.size() || b[p] == '>') { ++p; break; }
            if (b[p] == '/') { ++p; continue; }
            if (readAttr(b, p, "id", id)) gotId = true;
            else if (readAttr(b, p, "name", name)) {}
            else if (readAttr(b, p, "value", value)) gotValue = true;
            else {  // unknown attribute: skip to whitespace or '>'
                while (p < b.size() && b[p] != ' ' && b[p] != '\t' && b[p] != '\r' &&
                       b[p] != '\n' && b[p] != '>') ++p;
            }
        }
        if (gotId && gotValue) {
            Param item;
            item.id = id;
            item.name = name;
            item.value = std::strtod(value.c_str(), nullptr);
            bool duplicate = false;
            for (const auto& e : out) if (e.id == item.id) { duplicate = true; break; }
            if (!duplicate) out.push_back(item);
        }
    }
    return out;
}
