// GENERIC. Plugin hot reload (Windows): the pieces the core wires together when shvi\hot_reload.on exists.
//
//   * Watcher      notices plugin files that were added, rebuilt or deleted, once each has stayed
//                  unchanged for a settle time (a linker writes a file in several steps).
//   * ShadowStore  loads plugins from copies, so the files in shvi\plugins are never locked and a
//                  build can overwrite them while the game runs. Each copy gets its own folder, so
//                  the module keeps its file name; the plugin's .pdb is copied next to it.
//   * module names GetModuleFileNameW/A (kernelbase) answer with the plugin's own path in
//                  shvi\plugins for a module loaded from a copy, so a plugin (shvi_mod_path) still
//                  finds the files beside its .asi.
//
// The core does the unload itself (core_main.cpp, ReloadChangedPlugins): on the game thread, between
// ticks, when no plugin code runs there.
#pragma once
#include <windows.h>

#include <cstdint>
#include <optional>
#include <string_view>
#include <string>
#include <vector>

namespace shvi::reload {

struct FileStamp {
    std::uint64_t size = 0;
    std::uint64_t writeTime = 0;  // FILETIME as 100 ns ticks
    bool operator==(const FileStamp&) const = default;
};

struct DirEntry {
    std::wstring name;  // file name only, e.g. trainer.asi
    FileStamp stamp;
};

// Files in dir whose name ends in ext (case-insensitive), sorted by name. Empty when dir is missing.
std::vector<DirEntry> ListDir(const std::wstring& dir, const std::wstring& ext);

// Debounced change detection over successive directory listings. No I/O: feed it ListDir results.
class Watcher {
public:
    enum class Kind { Added, Changed, Removed };
    struct Change {
        Kind kind;
        std::wstring name;
        FileStamp stamp;  // the new stamp (zero for Removed)
    };

    explicit Watcher(std::uint64_t settleMs = 750) : settleMs_(settleMs) {}

    // What is loaded now: the baseline later listings are compared against.
    void Prime(const std::vector<DirEntry>& now);
    // Changes that have been stable for settleMs. A reported change is reported again on every
    // Update until the caller calls Commit (done, or failed for good) for it; a caller that hits a
    // transient failure (the file is still locked) simply leaves it to the next Update.
    std::vector<Change> Update(const std::vector<DirEntry>& now, std::uint64_t nowMs);
    // The baseline for name becomes stamp (std::nullopt: the file is gone).
    void Commit(const std::wstring& name, std::optional<FileStamp> stamp);

private:
    struct Entry {
        std::wstring name;
        std::optional<FileStamp> baseline;  // what is loaded
        std::optional<FileStamp> seen;      // what the last listing showed
        std::uint64_t seenSince = 0;        // when `seen` was first seen
    };
    Entry& At(const std::wstring& name);
    std::uint64_t settleMs_;
    std::vector<Entry> entries_;
};

// Copies of plugin files, one folder per copy: <root>\<pid>-<n>\<name>.
class ShadowStore {
public:
    explicit ShadowStore(std::wstring root) : root_(std::move(root)) {}
    const std::wstring& Root() const { return root_; }
    // Deletes the copy folders earlier runs left behind (folders a running game still uses stay).
    void SweepStale() const;
    // Copies source (and source's .pdb, if there is one) into a new folder. Returns the copy's path,
    // or empty with *error set (e.g. the file is still being written).
    std::wstring Copy(const std::wstring& source, std::string* error);
    // Deletes a copy made by Copy, its .pdb and its folder (after FreeLibrary).
    void Discard(const std::wstring& copy) const;

private:
    std::wstring root_;
    unsigned next_ = 0;
};

// <copyRoot>\<folder>\<file> -> <sourceDir>\<file>; nullopt for any other path (case-insensitive).
std::optional<std::wstring> RedirectPath(std::wstring_view path, std::wstring_view copyRoot,
                                         std::wstring_view sourceDir);
// GetModuleFileNameW/A hooks (MinHook, kernelbase): a module whose real path is in a copy folder under
// copyRoot answers with RedirectPath's path. By path, not by handle, so it holds in the plugin's DllMain
// too. Once per process; a second call with the same folders is a no-op.
bool InstallModuleNameHook(const std::wstring& copyRoot, const std::wstring& sourceDir, std::string* error);
bool ModuleNameHookInstalled();
// GetModuleFileName's result for a buffer of `size` characters: the copied length, truncated and
// NUL-terminated with ERROR_INSUFFICIENT_BUFFER like Windows when the path does not fit.
DWORD CopyModuleName(const std::wstring& path, wchar_t* buf, DWORD size);
DWORD CopyModuleName(const std::string& path, char* buf, DWORD size);

}  // namespace shvi::reload
