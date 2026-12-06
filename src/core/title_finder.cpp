#include "title_finder.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <cwctype>

namespace shvi::title {
namespace {

constexpr std::size_t kHeaderBytes = 0x1000;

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

bool EndsWithExe(const std::wstring& s) {
    if (s.size() < 4) return false;
    std::wstring tail = s.substr(s.size() - 4);
    for (auto& c : tail) c = static_cast<wchar_t>(std::towlower(c));
    return tail == L".exe";
}

const IMAGE_NT_HEADERS64* NtHeaders(const std::uint8_t* headers, std::size_t size) {
    if (size < sizeof(IMAGE_DOS_HEADER)) return nullptr;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(headers);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return nullptr;
    if (static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > size) return nullptr;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(headers + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
    return nt;
}

bool HeadersMatch(std::uintptr_t base, const TitleFile& file) {
    std::uint8_t headers[kHeaderBytes];
    if (!SafeRead(base, headers, sizeof(headers))) return false;
    auto nt = NtHeaders(headers, sizeof(headers));
    return nt && nt->FileHeader.TimeDateStamp == file.timeDateStamp &&
           nt->OptionalHeader.SizeOfImage == file.sizeOfImage;
}

bool ImportsBound(std::uintptr_t base, const TitleFile& file) {
    if (file.iatRva == 0) return true;
    std::uint64_t slot = 0;
    if (!SafeRead(base + file.iatRva, &slot, sizeof(slot))) return false;
    return slot != 0 && slot != file.iatFileValue;
}

bool IsRunningTitle(std::uintptr_t base, const TitleFile& file) {
    return HeadersMatch(base, file) && ImportsBound(base, file);
}

std::optional<std::size_t> RvaToFileOffset(const IMAGE_NT_HEADERS64* nt, std::uint32_t rva) {
    auto section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        DWORD span = (std::max)(section->Misc.VirtualSize, section->SizeOfRawData);
        if (rva >= section->VirtualAddress && rva < section->VirtualAddress + span)
            return section->PointerToRawData + (rva - section->VirtualAddress);
    }
    return std::nullopt;
}

bool ReadFileAt(HANDLE h, std::uint64_t offset, void* out, DWORD size) {
    LARGE_INTEGER pos;
    pos.QuadPart = static_cast<LONGLONG>(offset);
    DWORD got = 0;
    return SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && ReadFile(h, out, size, &got, nullptr) && got == size;
}

}  // namespace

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
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            bool ok = true;
            if (dir.VirtualAddress && dir.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
                IMAGE_IMPORT_DESCRIPTOR desc{};
                auto descOff = RvaToFileOffset(nt, dir.VirtualAddress);
                ok = descOff && ReadFileAt(h, *descOff, &desc, sizeof(desc));
                if (ok && desc.FirstThunk) {
                    auto slotOff = RvaToFileOffset(nt, desc.FirstThunk);
                    ok = slotOff && ReadFileAt(h, *slotOff, &f.iatFileValue, sizeof(f.iatFileValue));
                    f.iatRva = desc.FirstThunk;
                }
            }
            if (ok) result = f;
        }
    }
    CloseHandle(h);
    return result;
}

namespace {
bool IsImageStart(const MEMORY_BASIC_INFORMATION& mbi) {
    return mbi.State == MEM_COMMIT && mbi.BaseAddress == mbi.AllocationBase && mbi.RegionSize >= kHeaderBytes &&
           Readable(mbi.Protect);
}
}  // namespace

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
