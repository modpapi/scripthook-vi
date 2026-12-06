// GENERIC. Finds a title image that a runner (a compatibility layer such as larp)
// mapped itself, so the loader never listed it as a module. The runner names the
// title exe on its command line. A memory region counts as the running title when
// its headers match the file, it is laid out as an image (the import directory
// sits at its RVA, not at its file offset), and its imports are bound: the first
// and last slot of every import descriptor no longer hold the values from the file.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shvi::title {

struct ImportSlot {
    std::uint32_t rva = 0;
    std::uint64_t fileValue = 0;  // the slot as written in the file
};

struct TitleFile {
    std::wstring path;
    std::uint32_t timeDateStamp = 0;
    std::uint32_t sizeOfImage = 0;
    std::uint64_t imageBase = 0;
    // The first import descriptor, which a loader never changes: proves the image layout.
    // importRva is 0 when the exe imports nothing.
    std::uint32_t importRva = 0;
    std::uint32_t importName = 0;
    std::uint32_t importFirstThunk = 0;
    std::vector<ImportSlot> slots;  // first and last slot of each descriptor
};

// Arguments after argv[0] that end in ".exe" and name an existing file.
std::vector<std::wstring> ExeArguments(const wchar_t* commandLine);

std::optional<TitleFile> ReadTitleFile(const std::wstring& path);

// Base of a mapped copy of `file` whose imports are bound, or 0.
std::uintptr_t FindRunningTitle(const TitleFile& file);

}  // namespace shvi::title
