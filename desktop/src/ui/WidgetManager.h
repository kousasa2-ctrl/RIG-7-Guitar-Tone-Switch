#pragma once
#include <functional>
#include <string>
#include <vector>
#include <unordered_map>
#include <utility>

struct WidgetState {
    std::string id;
    std::string title;
    bool visible = true;
    bool expanded = false;      // false = compact, true = expanded
    bool settingsOpen = false;
    // per-widget settings (simple string map)
    std::unordered_map<std::string, std::string> settings;
    std::string get(const std::string& k, const std::string& def = "") const {
        auto it = settings.find(k); return it == settings.end() ? def : it->second;
    }
    void set(const std::string& k, const std::string& v) { settings[k] = v; }
    int getInt(const std::string& k, int def = 0) const {
        auto it = settings.find(k); if (it == settings.end()) return def;
        try { return std::stoi(it->second); } catch (...) { return def; }
    }
    float getFloat(const std::string& k, float def = 0.0f) const {
        auto it = settings.find(k); if (it == settings.end()) return def;
        try { return std::stof(it->second); } catch (...) { return def; }
    }
};

class WidgetManager {
public:
    using DrawFn = std::function<void(WidgetState& w, float width)>;
    using HeightFn = std::function<float(const WidgetState& w, float width)>;

    void registerWidget(const std::string& id, const std::string& title, bool visibleDefault = true) {
        if (findEntry(id)) return;
        Entry e;
        e.state.id = id;
        e.state.title = title;
        e.state.visible = visibleDefault;
        entries_.push_back(std::move(e));
    }
    void setDrawCallback(const std::string& id, DrawFn fn) {
        if (auto* e = findEntry(id)) e->draw = std::move(fn);
    }
    void setHeightCallback(const std::string& id, HeightFn fn) {
        if (auto* e = findEntry(id)) e->height = std::move(fn);
    }

    // Render the whole panel content (call inside an existing ImGui window/region).
    void render(float panelWidth);

    WidgetState* find(const std::string& id) {
        if (auto* e = findEntry(id)) return &e->state;
        return nullptr;
    }
    const std::vector<WidgetState>& widgets() const { return widgets_; }
    std::vector<WidgetState>& widgets() { return widgets_; }

    void resetToDefault() {
        const char* order[] = {"audio_visualizer","system_monitor","tuner","metronome","fretboard","recorder_daw"};
        std::vector<Entry> sorted;
        for (auto* id : order) {
            for (auto& e : entries_) if (e.state.id == id) { sorted.push_back(e); break; }
        }
        for (auto& e : entries_) {
            bool found=false; for (auto& s: sorted) if (s.state.id==e.state.id) found=true;
            if (!found) sorted.push_back(e);
        }
        entries_ = std::move(sorted);
        for (auto& e : entries_) { e.state.visible = true; e.state.expanded = false; e.state.settingsOpen = false; }
    }

    // Persistence (inline, no imgui dependency)
    // convenience for host_state line-based format
    void applyLine(const std::string& key, const std::string& value) {
        if (key == "widgetLayout") { deserialize(value); }
    }
    std::vector<std::pair<std::string,std::string>> toLines() const {
        return {{"widgetLayout", serialize()}};
    }

    std::string serialize() const {
        // format: id|visible|expanded|settingsOpen|k=v,k=v;id2|...
        std::string out;
        bool first = true;
        for (const auto& e : entries_) {
            if (!first) out += ";";
            first = false;
            auto esc = [](const std::string& s){
                std::string o; o.reserve(s.size());
                for (char c: s){ if(c=='%')o+="%25"; else if(c=='\n')o+="%0A"; else if(c=='\r')o+="%0D"; else if(c=='=')o+="%3D"; else if(c==';')o+="%3B"; else if(c==',')o+="%2C"; else if(c=='|')o+="%7C"; else o+=c; }
                return o;
            };
            out += esc(e.state.id) + "|";
            out += (e.state.visible?"1":"0"); out += "|";
            out += (e.state.expanded?"1":"0"); out += "|";
            out += (e.state.settingsOpen?"1":"0"); out += "|";
            bool fk=true;
            for (const auto& kv : e.state.settings) {
                if (!fk) out += ",";
                fk=false;
                out += esc(kv.first) + "=" + esc(kv.second);
            }
        }
        return out;
    }

    void deserialize(const std::string& data) {
        if (data.empty()) return;
        auto unesc = [](const std::string& s){
            std::string o; o.reserve(s.size());
            for (size_t i=0;i<s.size();++i) {
                if (s[i]=='%' && i+2 < s.size()) {
                    auto hex=[](char c)->int{ if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return 10+c-'a'; if(c>='A'&&c<='F')return 10+c-'A'; return -1;};
                    int h1=hex(s[i+1]), h2=hex(s[i+2]);
                    if(h1>=0&&h2>=0){ o.push_back(static_cast<char>((h1<<4)|h2)); i+=2; continue; }
                }
                o.push_back(s[i]);
            }
            return o;
        };
        std::vector<Entry> newOrder;
        std::vector<bool> used(entries_.size(), false);
        size_t start = 0;
        while (start <= data.size()) {
            size_t end = data.find(';', start);
            std::string tok = data.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!tok.empty()) {
                std::vector<std::string> parts;
                size_t p0=0;
                while (p0 <= tok.size()) {
                    size_t p1 = tok.find('|', p0);
                    parts.push_back(tok.substr(p0, p1==std::string::npos?std::string::npos : p1-p0));
                    if (p1==std::string::npos) break;
                    p0 = p1+1;
                }
                if (!parts.empty()) {
                    std::string id = unesc(parts[0]);
                    int idx = -1;
                    for (int i=0;i<(int)entries_.size();++i) if (entries_[i].state.id == id) { idx=i; break; }
                    if (idx >= 0) {
                        Entry e = entries_[(size_t)idx];
                        if (parts.size() > 1) e.state.visible = (parts[1] == "1");
                        if (parts.size() > 2) e.state.expanded = (parts[2] == "1");
                        if (parts.size() > 3) e.state.settingsOpen = (parts[3] == "1");
                        if (parts.size() > 4) {
                            std::string kvs = parts[4];
                            size_t k0=0;
                            while (k0 <= kvs.size() && !kvs.empty()) {
                                size_t k1 = kvs.find(',', k0);
                                std::string kv = kvs.substr(k0, k1==std::string::npos?std::string::npos:k1-k0);
                                auto eq = kv.find('=');
                                if (eq != std::string::npos) e.state.settings[unesc(kv.substr(0,eq))] = unesc(kv.substr(eq+1));
                                if (k1==std::string::npos) break;
                                k0=k1+1;
                            }
                        }
                        newOrder.push_back(std::move(e));
                        used[(size_t)idx] = true;
                    }
                }
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        for (int i=0;i<(int)entries_.size();++i) if (!used[(size_t)i]) newOrder.push_back(entries_[(size_t)i]);
        if (!newOrder.empty()) entries_ = std::move(newOrder);
    }

private:
    struct Entry {
        WidgetState state;
        DrawFn draw;
        HeightFn height;
    };
    std::vector<Entry> entries_;
    std::vector<WidgetState> widgets_; // unused
    Entry* findEntry(const std::string& id) {
        for (auto& e : entries_) if (e.state.id == id) return &e;
        return nullptr;
    }
public:
    std::vector<Entry>& entries() { return entries_; }
    const std::vector<Entry>& entries() const { return entries_; }
};
