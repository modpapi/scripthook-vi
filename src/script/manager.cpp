#include "manager.h"
#include "guard.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace shvi::script {

namespace fs = std::filesystem;

fs::path ModuleFolder(const void* address) {
#if defined(_WIN32)
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &m)) {
        wchar_t buf[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(m, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
        if (n) return fs::path(std::wstring(buf, n)).parent_path();
    }
#else
    Dl_info info;
    if (dladdr(address, &info) && info.dli_fname) return fs::absolute(fs::path(info.dli_fname)).parent_path();
#endif
    return fs::current_path();
}

fs::path DefaultScriptsDir(const void* inModule) {
    if (const char* env = std::getenv("SHVI_SCRIPTS")) {
        if (*env) return fs::path(env);
    }
    return ModuleFolder(inModule).parent_path() / "scripts";  // <shvi>\plugins\x.asi -> <shvi>\scripts
}

bool ReadTextFile(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF && static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF) out.erase(0, 3);  // UTF-8 BOM
    return true;
}

Manager::Manager(Env& env, ManagerConfig cfg) : env_(env), cfg_(std::move(cfg)) { dir_ = DefaultScriptsDir(reinterpret_cast<const void*>(&ReadTextFile)); }
Manager::~Manager() { Shutdown(); }

bool Manager::HasExt(const fs::path& p) const {
    const std::string x = p.extension().string();
    return std::find(cfg_.extensions.begin(), cfg_.extensions.end(), x) != cfg_.extensions.end();
}

std::vector<fs::path> Manager::Discover() const {
    std::vector<fs::path> found;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir_, ec)) {
        if (e.is_regular_file(ec) && HasExt(e.path())) {
            found.push_back(e.path());
        } else if (e.is_directory(ec)) {
            for (const std::string& x : cfg_.extensions) {
                fs::path main = e.path() / ("main" + x);
                if (fs::is_regular_file(main, ec)) { found.push_back(main); break; }
            }
        }
    }
    std::sort(found.begin(), found.end());
    return found;
}

int Manager::Start(void* module) {
    module_ = module;
    std::error_code ec;
    reload_ = !fs::exists(dir_ / "hot_reload.off", ec);
    return env_.api->script_register(module, &Manager::SupervisorMain, this);
}

void Manager::Shutdown() {
    shutdown_ = true;
    for (auto& i : instances_) i->stop = true;
}

bool Manager::Newer(const Instance& i, fs::file_time_type* stamp) const {
    std::error_code ec;
    auto t = fs::last_write_time(i.path, ec);
    if (ec) return false;
    *stamp = t;
    return t != i.stamp;
}

void Manager::SupervisorMain(void* self) { static_cast<Manager*>(self)->Supervise(); }

void Manager::InstanceMain(void* p) {
    Instance* inst = static_cast<Instance*>(p);
    Manager* m = inst->owner;
    std::string name = inst->path.parent_path().filename() == m->dir_.filename() ? inst->path.filename().string()
                                                                                  : (inst->path.parent_path().filename() / inst->path.filename()).string();
    struct Job {
        Manager* m;
        Instance* inst;
        const std::string* name;
    } job{m, inst, &name};
    ScriptScope scope(m->env_.runtime.c_str(), name);
    Fault fault;
    // A hardware fault in the script's interpreter or in a native it called ends this script, not the game.
    const bool ok = GuardedCall(
        [](void* p) {
            Job& j = *static_cast<Job*>(p);
            try {
                std::unique_ptr<ScriptEngine> engine = j.m->cfg_.make(j.m->env_, j.m->dir_);
                j.m->env_.Log("start " + *j.name);
                engine->Run(j.inst->path, j.inst->stop);
                j.m->env_.Log("end " + *j.name);
            } catch (const std::exception& e) {
                j.m->env_.Log(*j.name + ": " + e.what());
            } catch (...) {
                j.m->env_.Log(*j.name + ": unknown error");
            }
        },
        &job, &fault);
    if (!ok) m->env_.Log(name + ": script stopped after a " + Describe(fault) + "; the game and the other scripts go on");
    inst->done = true;
}

void Manager::Supervise() {
    env_.Log("scripts in " + dir_.string() + (reload_ ? " (reload on save)" : ""));
    for (;;) {
        if (shutdown_) return;
        std::vector<fs::path> found = Discover();
        // Stop what changed or vanished.
        for (auto& inst : instances_) {
            if (inst->stop || inst->done) continue;
            fs::file_time_type t;
            const bool gone = std::find(found.begin(), found.end(), inst->path) == found.end();
            if (gone || (reload_ && Newer(*inst, &t))) inst->stop = true;
        }
        // Start what is new, or changed and finished stopping.
        for (const fs::path& p : found) {
            bool running = false;
            for (auto& inst : instances_)
                if (inst->path == p && !inst->done) running = true;
            if (running) continue;
            Instance* last = nullptr;
            for (auto& inst : instances_)
                if (inst->path == p) last = inst.get();
            fs::file_time_type t{};
            std::error_code ec;
            t = fs::last_write_time(p, ec);
            if (last && last->stamp == t) continue;  // running, or ended by itself: nothing to do until the file changes
            auto inst = std::make_unique<Instance>();
            inst->path = p;
            inst->stamp = t;
            inst->owner = this;
            Instance* raw = inst.get();
            instances_.push_back(std::move(inst));
            env_.api->script_register(module_, &Manager::InstanceMain, raw);
        }
        // Drop finished instances we no longer need to remember (keep the newest per path).
        instances_.erase(std::remove_if(instances_.begin(), instances_.end(), [&](const std::unique_ptr<Instance>& a) {
            if (!a->done) return false;
            for (auto& b : instances_)
                if (b.get() != a.get() && b->path == a->path && b->stamp > a->stamp) return true;
            return false;
        }), instances_.end());
        env_.api->script_wait(1000);
    }
}

}  // namespace shvi::script
