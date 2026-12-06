// GENERIC. Finds a title image that a runner (a compatibility layer such as larp)
// mapped itself, so the loader never listed it as a module. The runner names the
// title exe on its command line. The image counts as running once its imports
// are bound: the first import slot no longer holds the value from the file.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shvi::title {

struct TitleFile {
    std::wstring path;
    std::uint32_t timeDateStamp = 0;
    std::uint32_t sizeOfImage = 0;
    std::uint64_t imageBase = 0;
    std::uint32_t iatRva = 0;        // first import slot; 0 when the exe imports nothing
    std::uint64_t iatFileValue = 0;  // that slot as written in the file
};

// Arguments after argv[0] that end in ".exe" and name an existing file.
std::vector<std::wstring> ExeArguments(const wchar_t* commandLine);

std::optional<TitleFile> ReadTitleFile(const std::wstring& path);

// Base of a mapped copy of `file` whose imports are bound, or 0.
std::uintptr_t FindRunningTitle(const TitleFile& file);

}  // namespace shvi::title
