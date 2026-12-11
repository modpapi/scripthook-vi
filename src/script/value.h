// PORTABLE. The language-neutral value the Lua, JavaScript and .NET bindings exchange with the native invoker.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace shvi::script {

struct Value {
    enum class Kind : std::uint8_t { Nil, Bool, Int, Float, Str, Vec, List };
    Kind kind = Kind::Nil;
    std::int64_t i = 0;   // Bool, Int
    double f = 0;         // Float
    float v[3] = {};      // Vec
    std::string s;        // Str
    std::vector<Value> items;  // List

    static Value Nil() { return {}; }
    static Value Bool(bool b) { Value x; x.kind = Kind::Bool; x.i = b; return x; }
    static Value Int(std::int64_t n) { Value x; x.kind = Kind::Int; x.i = n; return x; }
    static Value Float(double d) { Value x; x.kind = Kind::Float; x.f = d; return x; }
    static Value Str(std::string t) { Value x; x.kind = Kind::Str; x.s = std::move(t); return x; }
    static Value Vec(float a, float b, float c) { Value x; x.kind = Kind::Vec; x.v[0] = a; x.v[1] = b; x.v[2] = c; return x; }
    static Value List(std::vector<Value> it) { Value x; x.kind = Kind::List; x.items = std::move(it); return x; }

    bool IsNumber() const { return kind == Kind::Int || kind == Kind::Float || kind == Kind::Bool; }
    std::int64_t AsInt() const {
        switch (kind) {
            case Kind::Bool: case Kind::Int: return i;
            case Kind::Float: return static_cast<std::int64_t>(f);
            default: return 0;
        }
    }
    double AsFloat() const {
        switch (kind) {
            case Kind::Bool: case Kind::Int: return static_cast<double>(i);
            case Kind::Float: return f;
            default: return 0;
        }
    }
    bool Truthy() const {
        switch (kind) {
            case Kind::Nil: return false;
            case Kind::Bool: case Kind::Int: return i != 0;
            case Kind::Float: return f != 0;
            default: return true;
        }
    }
};

}  // namespace shvi::script
