// GENERIC. Finds a title image that a runner (a compatibility layer such as larp)
// mapped itself, so the loader never listed it as a module. The runner names the
// title exe on its command line. A memory region counts as the running title when
// its headers match the file, it is laid out as an image (the import directory
// sits at its RVA, not at its file offset), and its imports are bound: the first
// and last slot of every import descriptor no longer hold the values from the file.
// Also finds a title image a layer loaded as a module (LoadedImages, PickGameImage).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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

// A title image a layer loaded through the Windows loader. VIctory and its forks load it as
// victory-image-<hash>.dll, darner as darner-image-<hash>.dll, next to the title's own DLLs
// (Bink, XCurl, ...) under the same kind of name; a layer may rename them, so the image is also
// known by the PDB its CodeView record names.
struct LoadedImage {
    std::uintptr_t base = 0;
    std::uint32_t sizeOfImage = 0;
    std::wstring name;    // module file name
    std::string pdbPath;  // from the CodeView (RSDS) record; empty if none
};

struct GameImageRule {
    std::vector<std::string_view> pdbNames;       // file names, e.g. game_scarlett_master.pdb
    std::vector<std::wstring_view> namePrefixes;  // e.g. victory-image-
    std::uint32_t minSize = 0;                    // smaller ones are the title's DLLs
};

// The PDB path in the CodeView (RSDS) debug record of a PE `size` bytes long, or empty.
// fileLayout: `data` is the file as on disk; else the image as mapped. Never reads past `size`.
std::string_view CodeViewPdbPath(const std::uint8_t* data, std::size_t size, bool fileLayout);

// The file name of `pdbPath` (either slash) equals `name`, case-insensitively.
bool PdbFileNameIs(std::string_view pdbPath, std::string_view name);

// The exe a PDB was linked for: ...\game_scarlett_master.pdb -> game_scarlett_master.exe.
std::wstring ExeNameFromPdb(std::string_view pdbPath);

// The largest image that names one of the rule's PDBs or starts with one of its prefixes, when it
// is at least rule.minSize; else nullopt.
std::optional<LoadedImage> PickGameImage(const std::vector<LoadedImage>& images, const GameImageRule& rule);

// Every module of this process, with its size and PDB path.
std::vector<LoadedImage> LoadedImages();

}  // namespace shvi::title
