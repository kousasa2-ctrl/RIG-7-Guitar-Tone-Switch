#include "presets/PresetCatalog.h"
#include "core/Logger.h"
#include "AppPaths.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>

namespace PresetCsv {

std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

// Normalize a preset name for matching: trim, strip optional .ngrr, lower.
std::string normalizePresetName(const std::string& raw) {
    std::string s = trim(raw);
    // strip .ngrr extension if present
    if (s.size() > 5) {
        std::string tail = s.substr(s.size() - 5);
        for (auto& c : tail) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tail == ".ngrr") s = s.substr(0, s.size() - 5);
    }
    s = trim(s);
    return lower(s);
}

static std::vector<std::string> splitLine(const std::string& line, int maxColumns) {
    std::vector<std::string> out;
    std::string field;
    bool inQuotes = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') {
            if (inQuotes && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                inQuotes = !inQuotes;
            }
        } else if (c == ';' && !inQuotes) {
            out.push_back(trim(field));
            field.clear();
            if (maxColumns > 0 && static_cast<int>(out.size()) >= maxColumns) return out;
        } else {
            field.push_back(c);
        }
    }
    out.push_back(trim(field));
    return out;
}

std::vector<std::vector<std::string>> parse(const std::string& path, int maxColumns) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path, std::ios::binary);
    if (!in) return rows;
    std::string line;
    // Strip UTF-8 BOM on the first line.
    bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
            first = false;
        }
        rows.push_back(splitLine(line, maxColumns));
    }
    return rows;
}

}  // namespace PresetCsv

const std::vector<std::string>& PresetEntry::tags(PresetDimension d) const {
    switch (d) {
        case PresetDimension::Instrument: return instruments;
        case PresetDimension::Type: return types;
        case PresetDimension::Amp: return amps;
        case PresetDimension::Genre: return genres;
        case PresetDimension::Character: return characters;
        case PresetDimension::Author: return authors;
        default: return instruments;
    }
}

namespace {

struct CsvIndex {
    // preset entry index -> list of tag indices (into values)
    std::unordered_map<std::string, std::vector<std::size_t>> presetToTags;
    std::vector<std::string> values; // tags that have >=1 preset name in CSV rows below
    std::size_t rawTagCount = 0;
    std::size_t mappedPresetRows = 0;
};

static bool fileExists(const std::string& p) {
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(std::filesystem::path(p), ec);
}

static std::string resolveCsv(const std::vector<std::string>& dirs, const std::vector<std::string>& names) {
    for (const auto& dir : dirs) {
        if (dir.empty()) continue;
        for (const auto& name : names) {
            std::filesystem::path p = std::filesystem::path(dir) / name;
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) return p.string();
        }
    }
    return {};
}

CsvIndex buildIndex(const std::string& path, int maxColumns,
                    const std::unordered_map<std::string, std::size_t>& nameToEntry,
                    const std::vector<std::string>& canonical = {}) {
    CsvIndex idx;
    auto rows = PresetCsv::parse(path, maxColumns);
    if (rows.size() < 2) return idx;
    const auto& header = rows.front();
    idx.rawTagCount = header.size();

    // Determine which columns have at least one non-empty preset name in rows below.
    std::vector<bool> hasRow(header.size(), false);
    for (std::size_t r = 1; r < rows.size(); ++r) {
        for (std::size_t col = 0; col < header.size() && col < rows[r].size(); ++col) {
            if (!PresetCsv::trim(rows[r][col]).empty()) hasRow[col] = true;
        }
    }

    auto normTag = [](std::string s) {
        s = PresetCsv::lower(PresetCsv::trim(s));
        // tolerate minor punctuation variants ("Hot Solo +" vs "Hot Solo")
        std::string out; out.reserve(s.size());
        for (char c : s) {
            if (c == '+') continue; // ignore '+'
            out.push_back(c);
        }
        // collapse spaces
        std::string collapsed; bool sp=false;
        for (char c: out) { if (c==' ') { if(!sp) collapsed.push_back(c); sp=true; } else { collapsed.push_back(c); sp=false; } }
        // trim end
        while(!collapsed.empty() && collapsed.back()==' ') collapsed.pop_back();
        return collapsed;
    };
    auto headerMatches = [&](std::size_t col, const std::string& want) -> bool {
        if (col >= header.size()) return false;
        return normTag(header[col]) == normTag(want);
    };

    // Build values list: canonical order if provided, else CSV header order (filtered).
    std::vector<int> colToNew(header.size(), -1);
    if (!canonical.empty()) {
        for (const auto& want : canonical) {
            // find matching column(s) in CSV header (also map aliases like "Hot Solo" -> "Hot Solo +")
            int primaryCol = -1;
            for (std::size_t col = 0; col < header.size(); ++col) {
                if (headerMatches(col, want)) { primaryCol = (int)col; break; }
            }
            if (primaryCol < 0) continue; // canonical tag not present in this CSV
            // ensure at least one matching column has rows
            bool anyRows = false;
            for (std::size_t col = 0; col < header.size(); ++col) {
                if (headerMatches(col, want) && hasRow[col]) { anyRows = true; break; }
            }
            if (!anyRows) continue;
            // avoid duplicates
            bool dup = false;
            for (const auto& v : idx.values) if (normTag(v) == normTag(want)) { dup = true; break; }
            if (dup) continue;
            const int newIdx = (int)idx.values.size();
            idx.values.push_back(PresetCsv::trim(want));
            // map ALL matching columns (aliases/dupes) to this canonical tag
            for (std::size_t col = 0; col < header.size(); ++col) {
                if (headerMatches(col, want)) colToNew[col] = newIdx;
            }
        }
    } else {
        for (std::size_t col = 0; col < header.size(); ++col) {
            const std::string tag = PresetCsv::trim(header[col]);
            if (tag.empty()) continue;
            if (!hasRow[col]) continue;
            colToNew[col] = (int)idx.values.size();
            idx.values.push_back(tag);
        }
    }

    for (std::size_t r = 1; r < rows.size(); ++r) {
        for (std::size_t col = 0; col < header.size() && col < rows[r].size(); ++col) {
            if (colToNew[col] < 0) continue;
            const std::string preset = PresetCsv::trim(rows[r][col]);
            if (preset.empty()) continue;
            idx.mappedPresetRows++;
            const auto it = nameToEntry.find(PresetCsv::normalizePresetName(preset));
            if (it == nameToEntry.end()) continue;
            idx.presetToTags[std::to_string(it->second)].push_back((std::size_t)colToNew[col]);
        }
    }

    // dedupe per entry
    for (auto& kv : idx.presetToTags) {
        auto& v = kv.second;
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    }
    return idx;
}

void applyIndex(const CsvIndex& idx, std::vector<PresetEntry>& entries,
                std::vector<std::string>& target, PresetDimension dim) {
    target = idx.values;
    for (const auto& kv : idx.presetToTags) {
        auto& entry = entries[static_cast<std::size_t>(std::stoul(kv.first))];
        auto& list = const_cast<std::vector<std::string>&>(entry.tags(dim));
        for (std::size_t c : kv.second) {
            if (c < idx.values.size()) list.push_back(idx.values[c]);
        }
        // dedupe
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
        if (!list.empty()) entry.uncategorized = false;
    }
}

}  // namespace

bool PresetCatalog::load(const std::string& databaseDir,
                         const std::vector<std::string>& ngrrPaths) {
    entries_.clear();
    for (const auto& p : ngrrPaths) {
        PresetEntry e;
        e.path = p;
        // Use UTF-8 stem so non-ASCII names match CSV (UTF-8) on Windows.
        {
            const auto stem = std::filesystem::path(p).stem().u8string();
            e.name = std::string(stem.begin(), stem.end());
        }
        e.name = PresetCsv::trim(e.name);
        entries_.push_back(std::move(e));
    }
    std::unordered_map<std::string, std::size_t> nameToEntry;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        nameToEntry[PresetCsv::normalizePresetName(entries_[i].name)] = i;
    }

    // Resolve database dir candidates.
    std::vector<std::string> dirs;
    auto pushDir = [&](const std::filesystem::path& p) {
        if (p.empty()) return;
        const std::string s = p.lexically_normal().string();
        for (const auto& d : dirs) if (d == s) return;
        dirs.push_back(s);
    };
    if (!databaseDir.empty()) pushDir(std::filesystem::path(databaseDir));

    // Explicit exe-relative candidates (robust when launched from build\Release etc.)
    const std::filesystem::path exe = AppPaths::exeDir();
    const std::filesystem::path cwd = AppPaths::cwdDir();
    const std::filesystem::path assetCandidates[] = {
        exe / "assets",
        exe / ".." / "assets",
        exe / ".." / ".." / "assets",
        cwd / "assets",
    };
    for (const auto& a : assetCandidates) {
        pushDir(a / "presets_db");
        pushDir(a); // also allow CSVs directly under assets/
    }

    // common fallbacks relative to cwd
    pushDir("assets/presets_db");
    pushDir("presets_db");
    pushDir("assets");
    pushDir(".");
    pushDir("../assets/presets_db");
    pushDir("../../assets/presets_db");

    auto loadDim = [&](const std::vector<std::string>& names, int maxCols, PresetDimension dim, const char* label,
                       const std::vector<std::string>& canonical) {
        const std::string path = resolveCsv(dirs, names);
        if (path.empty()) {
            riglog::warn(std::string("PresetCatalog: CSV not found for ") + label + " (using canonical fallback)");
            // Fallback: expose canonical tags so UI is usable even without CSV files.
            values_[static_cast<std::size_t>(dim)] = canonical;
            return CsvIndex{};
        }
        CsvIndex idx = buildIndex(path, maxCols, nameToEntry, canonical);
        applyIndex(idx, entries_, values_[static_cast<std::size_t>(dim)], dim);
        // If parsing yielded nothing but we have a canonical list, keep canonical as fallback.
        if (values_[static_cast<std::size_t>(dim)].empty() && !canonical.empty()) {
            riglog::warn(std::string("PresetCatalog: ") + label + " parsed 0 tags, using canonical fallback. file=" + path);
            values_[static_cast<std::size_t>(dim)] = canonical;
        }
        riglog::info(std::string("PresetCatalog: ") + label + " loaded from " + path +
                     " tags=" + std::to_string(values_[static_cast<std::size_t>(dim)].size()) +
                     " (raw=" + std::to_string(idx.rawTagCount) + ") rows=" + std::to_string(idx.mappedPresetRows));
        return idx;
    };

    const std::vector<std::string> canonInstruments = {"Bass","Drums","Guitar","Keys","Mixbus","Pads","Piano","Sequence/Loop","Special FX","Synth","Vocal"};
    const std::vector<std::string> canonTypes = {"Amps & Cabinets","Character","Delay","Distortion","Dynamics","EQ","Filter","Mix Chain","Modulation","Pitch","Reverb","Specialized"};
    const std::vector<std::string> canonCharacters = {"Clean","Colored","Complex","Creative","Dissonant","Distorted","Evolving","Mash-Up","Mixing","Modulated","Pitched","Plucks","Re-Sample","Rhythmic","Spacious","Special FX"};
    const std::vector<std::string> canonAmps = {"AC Box","AC Box XV","Bass Invader","Bass Pro","Bass Rage","Chicago","Citrus","Cool Plex","Fire Breather","Fire Seeker","Gratifier","High White","Hot Plex","Hot Solo +","Jazz Amp","Jump","Lead 800","Plex","Rammfire","Reverb Delight","Super Fast 100","Twang Reverb","Tweed Delight","Tweedman","Ultrasonic","Van 51"};
    const std::vector<std::string> canonGenres = {"Alternative","Ambient","Blues","Cinematic","Country","Electronica","Experimental","Funk & Soul","Hip Hop","Lofi","Metal","Pop","Rock","Stoner"};
    const std::vector<std::string> canonArtists = {"ACE (Skunk Anansie)","AYA","Alexander Dietz (HSB)","Andrew Bolooki","Bazzazian","Bernth","Bill Gould(FaithNoMore)","Bradford Cox","Brent Paschke (N.E.R.D)","Brian Cohen (Selva)","Dana Ruh","DannyBoyStyles","Derek Wells","Eric Krasno","Fennesz","Florent Garcia","Jens Bogren","Jesse C. (Maroon 5)","Joel Shearer","Justus West","Kerry McCoy (Deafheaven)","Kristian Kohle","Low Leaf","Michael Uzowuru","Nabihah Iqbal","Pete Thorn","Phil Collen (Def Leppard)","Rachel Eckroth","Richard Z. Kruspe","Rob Bisel","Swagg R'Celious","Tim Lefebvre","Vernon Reid","Yuyoyuppe","Yvette Young","Zola Jesus","方德-STOLEN秘密行动"};

    // Diagnostic context (helps when launched from unexpected working dir).
    riglog::info(std::string("PresetCatalog: exeDir=") + exe.string() + " cwd=" + cwd.string());
    {
        std::string checked;
        for (size_t i = 0; i < dirs.size(); ++i) { if (i) checked += " | "; checked += dirs[i]; }
        riglog::info(std::string("PresetCatalog: search dirs: ") + checked);
    }

    loadDim({"instruments.csv", "1_Input_Sources.csv", "input_sources.csv", "Input Sources.csv"}, 11, PresetDimension::Instrument, "Input Sources", canonInstruments);
    loadDim({"types.csv", "2_FX_Types.csv", "fx_types.csv", "FX Types.csv"}, -1, PresetDimension::Type, "FX Types", canonTypes);
    loadDim({"characters.csv", "3_Characters.csv", "characters2.csv", "Characters.csv"}, -1, PresetDimension::Character, "Characters", canonCharacters);
    loadDim({"amps.csv", "4_Amplifiers.csv", "amplifiers.csv", "Amplifiers.csv"}, -1, PresetDimension::Amp, "Amplifiers", canonAmps);
    loadDim({"genres.csv", "5_Genres.csv", "Genres.csv"}, -1, PresetDimension::Genre, "Genres", canonGenres);
    loadDim({"authors.csv", "6_Artists.csv", "artists.csv", "Artists.csv"}, -1, PresetDimension::Author, "Artists", canonArtists);

    // summary
    bool anyMissing = false;
    for (size_t di = 0; di < static_cast<size_t>(PresetDimension::Count); ++di) {
        // if a dimension ended up empty, that's a problem
        if (values_[di].empty()) anyMissing = true;
    }
    if (anyMissing) {
        riglog::warn("PresetCatalog: some categories have no tags after load; exeDir=" + exe.string() + " cwd=" + cwd.string());
    }
    riglog::info("PresetCatalog: total presets=" + std::to_string(entries_.size()));
    auto taggedCount = [&](PresetDimension d) -> std::size_t {
        std::size_t n = 0;
        for (const auto& e : entries_) if (!e.tags(d).empty()) ++n;
        return n;
    };
    riglog::info(std::string("PresetCatalog tagged presets: src=") + std::to_string(taggedCount(PresetDimension::Instrument)) +
                 " type=" + std::to_string(taggedCount(PresetDimension::Type)) +
                 " char=" + std::to_string(taggedCount(PresetDimension::Character)) +
                 " amp=" + std::to_string(taggedCount(PresetDimension::Amp)) +
                 " genre=" + std::to_string(taggedCount(PresetDimension::Genre)) +
                 " author=" + std::to_string(taggedCount(PresetDimension::Author)));
    return !entries_.empty();
}

std::vector<const PresetEntry*> PresetCatalog::filter(const PresetFilters& f,
                                                       PresetSort sort) const {
    auto matches = [](const std::vector<std::string>& tags, const std::string& wanted) {
        if (wanted.empty() || wanted == "All") return true;
        const auto lw = PresetCsv::lower(PresetCsv::trim(wanted));
        for (const auto& t : tags) {
            if (PresetCsv::lower(PresetCsv::trim(t)) == lw) return true;
        }
        return false;
    };
    const std::string search = PresetCsv::lower(PresetCsv::trim(f.search));
    std::vector<const PresetEntry*> out;
    for (const auto& e : entries_) {
        if (!search.empty() && PresetCsv::lower(e.name).find(search) == std::string::npos) continue;
        if (!matches(e.instruments, f.instrument)) continue;
        if (!matches(e.types, f.type)) continue;
        if (!matches(e.amps, f.amp)) continue;
        if (!matches(e.genres, f.genre)) continue;
        if (!matches(e.characters, f.character)) continue;
        if (!matches(e.authors, f.author)) continue;
        out.push_back(&e);
    }
    if (sort == PresetSort::Curated || sort == PresetSort::Custom) return out;
    auto firstTag = [](const std::vector<std::string>& tags) {
        return tags.empty() ? std::string() : tags.front();
    };
    auto byTag = [&](const PresetEntry* a, const PresetEntry* b,
                     const std::vector<std::string> PresetEntry::*field) {
        const std::string ta = PresetCsv::lower(firstTag(a->*field));
        const std::string tb = PresetCsv::lower(firstTag(b->*field));
        if (ta.empty() != tb.empty()) return !ta.empty();  // empty goes last
        if (ta == tb) return PresetCsv::lower(a->name) < PresetCsv::lower(b->name);
        return ta < tb;
    };
    std::sort(out.begin(), out.end(), [&](const PresetEntry* a, const PresetEntry* b) {
        switch (sort) {
            case PresetSort::AlphabeticalDesc:
                return PresetCsv::lower(a->name) > PresetCsv::lower(b->name);
            case PresetSort::ByAmp: return byTag(a, b, &PresetEntry::amps);
            case PresetSort::ByAuthor: return byTag(a, b, &PresetEntry::authors);
            case PresetSort::AlphabeticalAsc:
            default: return PresetCsv::lower(a->name) < PresetCsv::lower(b->name);
        }
    });
    return out;
}
