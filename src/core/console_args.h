// GENERIC. The words of the native console (console.h) and the tracer (trace.h): the native table
// indexed by name and id, the line tokenizer, arguments read by the table's parameter types, and VM
// cells shown by type. No Windows calls and no game: unit-tested with a fake table (tests/tests.cpp).
//
// Cells: a VI native takes and returns 8-byte VM cells. entity and vector3 take two each (a 16-byte
// script reference, a 16-byte x y z w vector), "cellsN" results take N, every other type one.
#pragma once
#include "native_table.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace shvi::console {

// Width of a parameter type in cells: entity and vector3 2, cellsN N, anything else 1.
int ParamCells(std::string_view type);
// Width of a result type in cells: none ("") 0, otherwise as ParamCells.
int ResultCells(std::string_view type);
// The parameter types to read arguments by: the table's, or `args` cells of "any" when the table
// gives none or its types do not add up to the native's cell count.
std::vector<std::string> EffectiveParams(const NativeEntry& n);
// "NAME(entity, bool) -> vector3  [confidence]".
std::string Signature(const NativeEntry& n);

std::string Upper(std::string_view s);

// The native table by name (case-insensitive) and by id. Holds its own copy of the entries.
class NativeCatalog {
public:
    NativeCatalog() = default;
    explicit NativeCatalog(std::vector<NativeEntry> natives);

    const NativeEntry* ByName(std::string_view name) const;
    // The handler id the table gives ("id"), or the engine hash of a name (EngineHash).
    const NativeEntry* ById(std::uint64_t id) const;
    // `trace` patterns: NAME, PREFIX* or 0xID (0x... is read as an id first, then as a name).
    std::vector<const NativeEntry*> Match(std::string_view pattern) const;
    // Names that start with `text`, then names that only contain it; at most `max`.
    std::vector<const NativeEntry*> Search(std::string_view text, std::size_t max) const;
    // Tab completion of a first word: the longest name prefix all matches share, or the first match
    // when that adds nothing. Empty when nothing starts with `word`.
    std::string Complete(std::string_view word) const;
    const std::vector<NativeEntry>& All() const { return natives_; }
    bool Empty() const { return natives_.empty(); }

private:
    std::size_t LowerBound(const std::string& key) const;
    std::vector<NativeEntry> natives_;  // sorted by upper-case name; names as the table spells them
    std::vector<std::string> keys_;     // upper-case names, parallel to natives_
    std::unordered_map<std::uint64_t, std::size_t> byId_;
};

// Splits a console line on blanks, commas and parentheses; "quoted text" stays one token, quotes kept.
std::vector<std::string> Tokenize(std::string_view line);
bool ParseInt(std::string_view t, std::uint64_t* out);   // 12, -1, 0x1F (two's complement for negatives)
bool ParseFloat(std::string_view t, float* out);         // 1, -2.5, 1.5f
bool ParseBool(std::string_view t, std::uint64_t* out);  // true/false, on/off, yes/no
bool Quoted(std::string_view t);                         // "text"

// A console result ($1, $2, ...): its type and up to four cells.
struct Result {
    std::string type;
    std::uint64_t cells[4] = {};
    int count = 0;
};

inline constexpr int kScratchBuffers = 8, kScratchCells = 8;  // &0..&7, 64 bytes each

// What the words in an argument stand for.
struct ArgEnv {
    // me, veh, here and the like: the game's (console.cpp). `upper` is the word in upper case.
    // False when it is not a word it knows for this type.
    std::function<bool(const std::string& upper, std::string_view type, std::uint64_t out[2])> word;
    const std::vector<Result>* results = nullptr;           // $n
    std::uint64_t (*scratch)[kScratchCells] = nullptr;      // &n: zeroed when named
    std::deque<std::string>* strings = nullptr;             // "text" passed by pointer lives here for the call
};

// Reads tokens[first..] by `params` into cells. Numbers (decimal, 0x hex, 1.5 for floats),
// true/false, "text" (its joaat for int/uint/hash, else a pointer to the UTF-8 text), $n, &n,
// entity refs as HI:LO hex or 0/none, vectors as x y z. False with *error on a bad or missing
// argument, or when tokens are left over.
bool ParseArgs(const std::vector<std::string>& params, const std::vector<std::string>& tokens, std::size_t first,
               const ArgEnv& env, std::vector<std::uint64_t>* cells, std::string* error);

// Reads a short printable NUL-terminated string at an address, or false. The console's reads under a
// guard; tests give a fake.
using StringProbe = std::function<bool(std::uint64_t address, std::string* out)>;

// One cell shown without a type: small numbers in decimal, larger in hex, a string it points to, or a
// plausible float.
std::string FormatAny(std::uint64_t v, const StringProbe& probe);
// Cells shown by types (", " between values). When the types do not add up to `count`, every cell is
// shown as FormatAny.
std::string FormatCells(const std::vector<std::string>& types, const std::uint64_t* cells, std::size_t count,
                        const StringProbe& probe);
// A result of `type` (ResultCells(type) cells; "cellsN" shown raw).
std::string FormatResult(std::string_view type, const std::uint64_t* cells, const StringProbe& probe);

}  // namespace shvi::console
