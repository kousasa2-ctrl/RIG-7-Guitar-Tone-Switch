#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// Minimal JSON value + parser + serializer for the RG01 control protocol
// (legacy_python/src/rigpk/net_proto.py compatible payloads). Supports
// objects (ordered keys), arrays, strings (incl. \uXXXX -> UTF-8),
// numbers (double), booleans and null. Not a general-purpose library:
// intentionally small and allocation-light enough for control traffic.
struct RigJson {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    std::vector<RigJson> arr;
    std::vector<std::pair<std::string, RigJson>> obj;

    static RigJson makeNull() { return RigJson{}; }
    static RigJson makeBool(bool v) { RigJson j; j.type = Type::Bool; j.boolean = v; return j; }
    static RigJson makeNumber(double v) { RigJson j; j.type = Type::Number; j.number = v; return j; }
    static RigJson makeString(std::string v) { RigJson j; j.type = Type::String; j.str = std::move(v); return j; }
    static RigJson makeArray() { RigJson j; j.type = Type::Array; return j; }
    static RigJson makeObject() { RigJson j; j.type = Type::Object; return j; }

    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }

    void set(const std::string& key, RigJson value) {
        type = Type::Object;
        for (auto& kv : obj) {
            if (kv.first == key) { kv.second = std::move(value); return; }
        }
        obj.emplace_back(key, std::move(value));
    }
    void push(RigJson value) {
        type = Type::Array;
        arr.push_back(std::move(value));
    }

    const RigJson* find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
    std::string findString(const std::string& key, const std::string& fallback = "") const {
        const RigJson* v = find(key);
        return (v && v->type == Type::String) ? v->str : fallback;
    }
    double findNumber(const std::string& key, double fallback = 0.0) const {
        const RigJson* v = find(key);
        return (v && v->type == Type::Number) ? v->number : fallback;
    }
    bool findBool(const std::string& key, bool fallback = false) const {
        const RigJson* v = find(key);
        return (v && v->type == Type::Bool) ? v->boolean : fallback;
    }

    std::string dump() const;
    static bool parse(const std::string& text, RigJson& out);
};
