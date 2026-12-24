#include "api/RigJson.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>

namespace {

struct Parser {
    const char* p = nullptr;
    const char* end = nullptr;
    int depth = 0;

    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool consume(char c) {
        ws();
        if (p < end && *p == c) { ++p; return true; }
        return false;
    }
    bool literal(const char* word) {
        const std::size_t n = std::strlen(word);
        if (static_cast<std::size_t>(end - p) >= n && std::memcmp(p, word, n) == 0) {
            p += n;
            return true;
        }
        return false;
    }
    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(unsigned& cp) {
        if (end - p < 4) return false;
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = p[i];
            cp <<= 4;
            if (c >= '0' && c <= '9') cp |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') cp |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        p += 4;
        return true;
    }
    bool stringValue(std::string& out) {
        if (p >= end || *p != '"') return false;
        ++p;
        out.clear();
        while (p < end) {
            const char c = *p++;
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (p >= end) return false;
            switch (*p++) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        const char* save = p;
                        p += 2;
                        unsigned lo = 0;
                        if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            p = save;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool value(RigJson& out) {
        if (++depth > 100) return false;
        ws();
        bool ok = false;
        if (p < end) {
            switch (*p) {
                case '{': {
                    ++p;
                    out = RigJson::makeObject();
                    ws();
                    if (consume('}')) { ok = true; break; }
                    while (true) {
                        ws();
                        std::string key;
                        if (!stringValue(key)) break;
                        if (!consume(':')) break;
                        RigJson v;
                        if (!value(v)) break;
                        out.obj.emplace_back(std::move(key), std::move(v));
                        if (consume(',')) continue;
                        ok = consume('}');
                        break;
                    }
                    break;
                }
                case '[': {
                    ++p;
                    out = RigJson::makeArray();
                    ws();
                    if (consume(']')) { ok = true; break; }
                    while (true) {
                        RigJson v;
                        if (!value(v)) break;
                        out.arr.push_back(std::move(v));
                        if (consume(',')) continue;
                        ok = consume(']');
                        break;
                    }
                    break;
                }
                case '"': {
                    std::string s;
                    ok = stringValue(s);
                    if (ok) out = RigJson::makeString(std::move(s));
                    break;
                }
                case 't': ok = literal("true"); if (ok) out = RigJson::makeBool(true); break;
                case 'f': ok = literal("false"); if (ok) out = RigJson::makeBool(false); break;
                case 'n': ok = literal("null"); if (ok) out = RigJson::makeNull(); break;
                default: {
                    if (*p == '-' || std::isdigit(static_cast<unsigned char>(*p))) {
                        char* after = nullptr;
                        const double d = std::strtod(p, &after);
                        if (after && after != p) {
                            p = after;
                            out = RigJson::makeNumber(d);
                            ok = true;
                        }
                    }
                    break;
                }
            }
        }
        --depth;
        return ok;
    }
};

void dumpString(const std::string& s, std::string& out) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

void dumpNumber(double v, std::string& out) {
    if (!std::isfinite(v)) { out += "null"; return; }
    if (v == std::trunc(v) && std::fabs(v) < 9.0e15) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
        out += buf;
        return;
    }
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    out += buf;
}

void dumpInto(const RigJson& j, std::string& out) {
    switch (j.type) {
        case RigJson::Type::Null: out += "null"; break;
        case RigJson::Type::Bool: out += j.boolean ? "true" : "false"; break;
        case RigJson::Type::Number: dumpNumber(j.number, out); break;
        case RigJson::Type::String: dumpString(j.str, out); break;
        case RigJson::Type::Array: {
            out += '[';
            for (std::size_t i = 0; i < j.arr.size(); ++i) {
                if (i) out += ',';
                dumpInto(j.arr[i], out);
            }
            out += ']';
            break;
        }
        case RigJson::Type::Object: {
            out += '{';
            for (std::size_t i = 0; i < j.obj.size(); ++i) {
                if (i) out += ',';
                dumpString(j.obj[i].first, out);
                out += ':';
                dumpInto(j.obj[i].second, out);
            }
            out += '}';
            break;
        }
    }
}

}  // namespace

std::string RigJson::dump() const {
    std::string out;
    dumpInto(*this, out);
    return out;
}

bool RigJson::parse(const std::string& text, RigJson& out) {
    Parser parser{text.data(), text.data() + text.size(), 0};
    RigJson v;
    if (!parser.value(v)) return false;
    parser.ws();
    if (parser.p != parser.end) return false;
    out = std::move(v);
    return true;
}
