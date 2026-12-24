#pragma once

#include <string>
#include <unordered_map>
#include <vector>

enum class PresetDimension { Instrument, Type, Amp, Genre, Character, Author, Count };

struct PresetEntry {
    std::string name;
    std::string path;
    std::vector<std::string> instruments;
    std::vector<std::string> types;
    std::vector<std::string> amps;
    std::vector<std::string> genres;
    std::vector<std::string> characters;
    std::vector<std::string> authors;
    bool uncategorized = true;

    const std::vector<std::string>& tags(PresetDimension d) const;
};

struct PresetFilters {
    std::string instrument;
    std::string type;
    std::string amp;
    std::string genre;
    std::string character;
    std::string author;
    std::string search;
};

enum class PresetSort { AlphabeticalAsc, AlphabeticalDesc, ByAmp, ByAuthor, Curated, Custom, Recent, FavoritesFirst };

class PresetCatalog {
public:
    bool load(const std::string& databaseDir, const std::vector<std::string>& ngrrPaths);
    const std::vector<PresetEntry>& entries() const { return entries_; }
    const std::vector<std::string>& values(PresetDimension d) const { return values_[static_cast<std::size_t>(d)]; }
    std::vector<const PresetEntry*> filter(const PresetFilters& f, PresetSort sort) const;

private:
    std::vector<PresetEntry> entries_;
    std::vector<std::string> values_[static_cast<std::size_t>(PresetDimension::Count)];
};

namespace PresetCsv {
std::vector<std::vector<std::string>> parse(const std::string& path,
                                            int maxColumns = -1);
std::string trim(const std::string& s);
std::string lower(std::string s);
}  // namespace PresetCsv
