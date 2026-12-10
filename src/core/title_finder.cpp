#include "title_finder.h"

#include <windows.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <cwctype>

namespace shvi::title {
namespace {

constexpr std::size_t kHeaderBytes = 0x1000;
constexpr std::uint32_t kMaxDescriptors = 4096;
constexpr std::uint32_t kMaxSlots = 1u << 16;

bool SafeRead(std::uintptr_t address, void* out, std::size_t size) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Readable(DWORD protect) {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    switch (protect & 0xFF) {
    case PAGE_READONLY:
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return true;
    default:
        return false;
    }
}

// Reads `size` bytes at `address` only when every page is committed and readable: a runner
// logs every access fault, even one SafeRead would catch.
bool ReadMapped(std::uintptr_t address, void* out, std::size_t size) {
    for (std::uintptr_t p = address, end = address + size; p < end;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(p), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT || !Readable(mbi.Protect) || mbi.RegionSize == 0) return false;
        p = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }
    return SafeRead(address, out, size);
}

bool EndsWithExe(const std::wstring& s) {
    if (s.size() < 4) return false;
    std::wstring tail = s.substr(s.size() - 4);
    for (auto& c : tail) c = static_cast<wchar_t>(std::towlower(c));
    return tail == L".exe";
}

// The NT headers, when they and the whole section table fit in `size` bytes.
const IMAGE_NT_HEADERS64* NtHeaders(const std::uint8_t* headers, std::size_t size) {
    if (size < sizeof(IMAGE_DOS_HEADER)) return nullptr;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(headers);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
    if (static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > size) return nullptr;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(headers + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
    auto sections = reinterpret_cast<const std::uint8_t*>(IMAGE_FIRST_SECTION(nt));
    if (sections < headers ||
        static_cast<std::size_t>(sections - headers) +
                std::size_t{nt->FileHeader.NumberOfSections} * sizeof(IMAGE_SECTION_HEADER) > size)
        return nullptr;
    return nt;
}

bool HeadersMatch(std::uintptr_t base, const TitleFile& file) {
    std::uint8_t headers[kHeaderBytes];
    if (!SafeRead(base, headers, sizeof(headers))) return false;
    auto nt = NtHeaders(headers, sizeof(headers));
    return nt && nt->FileHeader.TimeDateStamp == file.timeDateStamp &&
           nt->OptionalHeader.SizeOfImage == file.sizeOfImage;
}

// A plain copy of the exe file has the same headers; only an image has the first import
// descriptor at its RVA rather than at its file offset. Loaders never change a descriptor's
// Name or FirstThunk.
bool LaidOutAsImage(std::uintptr_t base, const TitleFile& file) {
    if (file.importRva == 0) return true;
    IMAGE_IMPORT_DESCRIPTOR desc{};
    return ReadMapped(base + file.importRva, &desc, sizeof(desc)) && desc.Name == file.importName &&
           desc.FirstThunk == file.importFirstThunk;
}

// A runner binds descriptors one after another, so check both ends of every one.
bool ImportsBound(std::uintptr_t base, const TitleFile& file) {
    for (const auto& slot : file.slots) {
        std::uint64_t value = 0;
        if (!ReadMapped(base + slot.rva, &value, sizeof(value))) return false;
        if (value == 0 || value == slot.fileValue) return false;
    }
    return true;
}

bool IsRunningTitle(std::uintptr_t base, const TitleFile& file) {
    return HeadersMatch(base, file) && LaidOutAsImage(base, file) && ImportsBound(base, file);
}

// File offset of `size` bytes at `rva`, when they all lie in one section's raw data.
std::optional<std::size_t> RvaToFileOffset(const IMAGE_NT_HEADERS64* nt, std::uint32_t rva, std::uint32_t size) {
    auto section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        std::uint64_t start = section->VirtualAddress, end = start + section->SizeOfRawData;
        if (rva >= start && std::uint64_t{rva} + size <= end)
            return std::size_t{section->PointerToRawData} + (rva - section->VirtualAddress);
    }
    return std::nullopt;
}

bool ReadFileAt(HANDLE h, std::uint64_t offset, void* out, DWORD size) {
    LARGE_INTEGER pos;
    pos.QuadPart = static_cast<LONGLONG>(offset);
    DWORD got = 0;
    return SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && ReadFile(h, out, size, &got, nullptr) && got == size;
}

bool ReadAtRva(HANDLE h, const IMAGE_NT_HEADERS64* nt, std::uint32_t rva, void* out, DWORD size) {
    auto off = RvaToFileOffset(nt, rva, size);
    return off && ReadFileAt(h, *off, out, size);
}

// The first descriptor, and the first and last slot of every descriptor, as the file has them.
bool ReadImports(HANDLE h, const IMAGE_NT_HEADERS64* nt, TitleFile& f) {
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || dir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR)) return true;
    const std::uint32_t count =
        (std::min)(static_cast<std::uint32_t>(dir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR)), kMaxDescriptors);
    for (std::uint32_t i = 0; i < count; ++i) {
        IMAGE_IMPORT_DESCRIPTOR desc{};
        const std::uint32_t descRva = dir.VirtualAddress + i * static_cast<std::uint32_t>(sizeof(desc));
        if (!ReadAtRva(h, nt, descRva, &desc, sizeof(desc))) return false;
        if (desc.Name == 0 && desc.FirstThunk == 0) break;
        if (i == 0) {
            f.importRva = descRva;
            f.importName = desc.Name;
            f.importFirstThunk = desc.FirstThunk;
        }
        if (desc.FirstThunk == 0) continue;

        ImportSlot first{desc.FirstThunk, 0};
        if (!ReadAtRva(h, nt, first.rva, &first.fileValue, sizeof(first.fileValue))) return false;
        if (first.fileValue == 0) continue;  // no imports in this descriptor: nothing to bind
        ImportSlot last = first;
        for (std::uint32_t n = 1; n < kMaxSlots; ++n) {
            ImportSlot next{desc.FirstThunk + n * static_cast<std::uint32_t>(sizeof(std::uint64_t)), 0};
            if (!ReadAtRva(h, nt, next.rva, &next.fileValue, sizeof(next.fileValue))) return false;
            if (next.fileValue == 0) break;
            last = next;
        }
        f.slots.push_back(first);
        if (last.rva != first.rva) f.slots.push_back(last);
    }
    return true;
}

bool IsImageStart(const MEMORY_BASIC_INFORMATION& mbi) {
    return mbi.State == MEM_COMMIT && mbi.BaseAddress == mbi.AllocationBase && mbi.RegionSize >= kHeaderBytes &&
           Readable(mbi.Protect);
}

std::string_view FileName(std::string_view path) {
    auto slash = path.find_last_of("\\/");
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

bool StartsWithI(const std::wstring& s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && _wcsnicmp(s.c_str(), prefix.data(), prefix.size()) == 0;
}

// Size and PDB path of a loaded module. A layer may still be writing to it, or have protected
// part of it, so every read is guarded. No C++ objects with destructors here (SEH).
bool ReadLoadedImage(std::uintptr_t base, std::uint32_t* size, char* pdb, std::size_t pdbCap) {
    __try {
        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew >= 0x1000) return false;
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            return false;
        *size = nt->OptionalHeader.SizeOfImage;
        std::string_view path = CodeViewPdbPath(reinterpret_cast<const std::uint8_t*>(base), *size, false);
        std::size_t n = path.size() < pdbCap ? path.size() : pdbCap - 1;
        std::memcpy(pdb, path.data(), n);
        pdb[n] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

std::string_view CodeViewPdbPath(const std::uint8_t* data, std::size_t size, bool fileLayout) {
    constexpr std::size_t kRsdsHeader = 24;  // "RSDS", GUID, age; then the NUL-terminated path
    auto nt = NtHeaders(data, size);
    if (!nt) return {};
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (!dir.VirtualAddress || dir.Size < sizeof(IMAGE_DEBUG_DIRECTORY)) return {};
    std::size_t dirAt = dir.VirtualAddress;
    if (fileLayout) {
        auto off = RvaToFileOffset(nt, dir.VirtualAddress, dir.Size);
        if (!off) return {};
        dirAt = *off;
    }
    if (dirAt > size || size - dirAt < dir.Size) return {};
    auto entry = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(data + dirAt);
    for (std::size_t i = 0; i < dir.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i, ++entry) {
        if (entry->Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry->SizeOfData <= kRsdsHeader) continue;
        std::size_t at = fileLayout ? entry->PointerToRawData : entry->AddressOfRawData;
        if (at == 0 || at > size || size - at < entry->SizeOfData) continue;
        if (std::memcmp(data + at, "RSDS", 4) != 0) continue;
        auto path = reinterpret_cast<const char*>(data + at + kRsdsHeader);
        return std::string_view(path, strnlen(path, entry->SizeOfData - kRsdsHeader));
    }
    return {};
}

bool PdbFileNameIs(std::string_view pdbPath, std::string_view name) {
    std::string_view file = FileName(pdbPath);
    return !name.empty() && file.size() == name.size() && _strnicmp(file.data(), name.data(), name.size()) == 0;
}

std::wstring ExeNameFromPdb(std::string_view pdbPath) {
    std::string_view file = FileName(pdbPath);
    if (auto dot = file.find_last_of('.'); dot != std::string_view::npos) file = file.substr(0, dot);
    if (file.empty()) return {};
    std::wstring out(file.begin(), file.end());  // PDB names from a linker are ASCII
    return out + L".exe";
}

std::optional<LoadedImage> PickGameImage(const std::vector<LoadedImage>& images, const GameImageRule& rule) {
    const LoadedImage* best = nullptr;
    for (const auto& img : images) {
        bool known = false;
        for (auto pdb : rule.pdbNames) known = known || PdbFileNameIs(img.pdbPath, pdb);
        for (auto prefix : rule.namePrefixes) known = known || StartsWithI(img.name, prefix);
        if (known && (!best || img.sizeOfImage > best->sizeOfImage)) best = &img;
    }
    if (!best || best->sizeOfImage < rule.minSize) return std::nullopt;
    return *best;
}

std::vector<LoadedImage> LoadedImages() {
    std::vector<LoadedImage> out;
    HANDLE self = GetCurrentProcess();
    std::vector<HMODULE> mods(512);
    DWORD need = 0;
    for (;;) {
        if (!K32EnumProcessModules(self, mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &need))
            return out;
        if (need <= mods.size() * sizeof(HMODULE)) break;
        mods.resize(need / sizeof(HMODULE) + 64);  // more loaded in the meantime: ask again
    }
    mods.resize(need / sizeof(HMODULE));
    for (HMODULE m : mods) {
        LoadedImage img;
        img.base = reinterpret_cast<std::uintptr_t>(m);
        char pdb[MAX_PATH * 2];
        if (!ReadLoadedImage(img.base, &img.sizeOfImage, pdb, sizeof(pdb))) continue;
        img.pdbPath = pdb;
        wchar_t name[MAX_PATH];
        DWORD n = K32GetModuleBaseNameW(self, m, name, MAX_PATH);
        img.name.assign(name, n);
        out.push_back(std::move(img));
    }
    return out;
}

std::vector<std::wstring> ExeArguments(const wchar_t* commandLine) {
    std::vector<std::wstring> out;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine, &argc);
    if (!argv) return out;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (EndsWithExe(arg) && GetFileAttributesW(arg.c_str()) != INVALID_FILE_ATTRIBUTES) out.push_back(arg);
    }
    LocalFree(argv);
    return out;
}

std::optional<TitleFile> ReadTitleFile(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    std::optional<TitleFile> result;
    std::uint8_t headers[kHeaderBytes] = {};
    if (ReadFileAt(h, 0, headers, sizeof(headers))) {
        if (auto nt = NtHeaders(headers, sizeof(headers))) {
            TitleFile f;
            f.path = path;
            f.timeDateStamp = nt->FileHeader.TimeDateStamp;
            f.sizeOfImage = nt->OptionalHeader.SizeOfImage;
            f.imageBase = nt->OptionalHeader.ImageBase;
            if (ReadImports(h, nt, f)) result = std::move(f);
        }
    }
    CloseHandle(h);
    return result;
}

std::uintptr_t FindRunningTitle(const TitleFile& file) {
    MEMORY_BASIC_INFORMATION mbi{};
    // Runners log every access fault, so check the preferred base is mapped before reading it.
    if (auto base = static_cast<std::uintptr_t>(file.imageBase);
        base && VirtualQuery(reinterpret_cast<LPCVOID>(base), &mbi, sizeof(mbi)) == sizeof(mbi) &&
        IsImageStart(mbi) && IsRunningTitle(base, file))
        return base;

    std::uintptr_t address = 0;
    while (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        auto region = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        if (mbi.RegionSize == 0) break;
        if (IsImageStart(mbi) && IsRunningTitle(region, file))
            return region;
        address = region + mbi.RegionSize;
    }
    return 0;
}

}  // namespace shvi::title
