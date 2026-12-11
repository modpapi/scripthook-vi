// PORTABLE. Native signatures (generated: tools/script/gen_sigs.js) and name lookup for the script runtimes.
//
// A script names a native the way GTA V scripts do: CreatePed, CREATE_PED, or NAMESPACE.CREATE_PED. All three
// find the same signature. Parameter / return classes (the strings in Sig):
//   i int  u uint or Hash  f float  b bool  e entity (2 cells)  v Vector3 (2 cells)  a any (1 cell)  s const char*
//   *X pointer to X (1 cell, an out parameter)   c<N> a result of N cells   - void
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace shvi::script {

struct Sig {
    const char* name;    // engine name, UPPER_SNAKE: what the host binds
    const char* ns;      // NativeDB namespace
    std::uint8_t cells;  // argument cells
    const char* ret;
    const char* params;
};

// All generated signatures, sorted by name.
const Sig* Sigs(std::size_t* count);
// UPPER_SNAKE -> PascalCase (SET_ENTITY_COORDS -> SetEntityCoords; a leading underscore is kept).
std::string PascalName(std::string_view upper);
// A script's spelling -> lookup key: lower case letters and digits only.
std::string NameKey(std::string_view name);
// The signature a script's spelling refers to, or nullptr.
const Sig* FindSig(std::string_view scriptName);

}  // namespace shvi::script
