#pragma once

#include <string>
#include <vector>

namespace NgrrLoader {
struct Param {
    std::string id;     // NI short id, e.g. "A", "MV"
    std::string name;   // human readable name, e.g. "Master Volume"
    double value = 0.0;
};
std::vector<std::string> scan(const std::string& directory);
bool read(const std::string& path, std::vector<char>& out);
// Returns the state blob fed to IComponent::setState. Validates the
// NI .ngrr header (uint32 size + hsin chunk); falls back to raw bytes.
bool extractState(const std::string& path, std::vector<char>& out);
// NI rack presets carry their audible settings as an XML <parameter> table.
// Extract it in file order (first occurrence of an id wins).
std::vector<Param> extractParameters(const std::string& path);
}  // namespace NgrrLoader
