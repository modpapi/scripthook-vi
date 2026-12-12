// ScriptHook VI trainer plugin. One source, every platform:
//   PC: trainer.asi -> <game>\shvi\plugins\     PS5: trainer.so -> /data/shvi/plugins/
//
// F4 opens/closes. Numpad 8/2 or arrow keys move, 4/6 or left/right change a value, 5/Enter selects,
// 0/Backspace goes back. With no-clip on, W/S (or numpad 9/3) move along the camera.
//
// All game logic is in trainer.hpp. This file is the host glue: input, the frame loop and drawing
// through whatever the host binds behind shvi/vi_ui.hpp (the overlay draw list on the Xbox build).
// A feature is offered only when the installed native table binds every native it calls; install
// nativedb/db/<build>/native_table_full.json as <game>\shvi\natives\<build>.json to get the full set.
#include "trainer.hpp"

#include <shvi/platform.h>
#include <shvi/vi_ui.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

std::uint32_t NowMs() {
    using namespace std::chrono;
    return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// Pictures of vehicle models, if the player has any: shvi\previews\<model name>.jpg or .png (16:9 looks
// best). A model without a picture just shows none. Nothing ships with the trainer.
class Previews {
public:
    explicit Previews(std::string shviDir) : dir_(std::move(shviDir)) {}

    // The texture of a model's picture, or 0. Each model is looked up once.
    std::uint32_t Get(trainer::ModelKey key, const std::string& name) {
        if (!key || name.empty()) return 0;
        for (const auto& [k, id] : seen_)
            if (k == key) return id;
        std::uint32_t id = 0;
        for (const char* extension : {".jpg", ".png"}) {
            const std::string file = "previews/" + name + extension;
            std::FILE* f = std::fopen((dir_ + file).c_str(), "rb");
            if (!f) continue;
            std::fclose(f);
            // Relative to the plugin's own folder (shvi\plugins), so a non-ASCII game path does not matter.
            if (shvi::texture_load(("../" + file).c_str(), &id) != SHVI_OK) id = 0;
            break;
        }
        seen_.emplace_back(key, id);
        return id;
    }

private:
    std::string dir_;
    std::vector<std::pair<trainer::ModelKey, std::uint32_t>> seen_;
};

shvi::ui::InputQueue g_input;
std::atomic<int> g_forward{0}, g_back{0};

void OnKey(std::uint32_t vk, int isDown, void* user) {
    if (vk == 'W' || vk == shvi::ui::vk::Numpad9) g_forward = isDown ? 1 : 0;
    if (vk == 'S' || vk == shvi::ui::vk::Numpad3) g_back = isDown ? 1 : 0;
    shvi::ui::InputQueue::OnKey(vk, isDown, user);
}

// The lines of a text file without their '\n' (like std::getline), or false if it cannot be opened. stdio, not
// <fstream>: iostreams pull libc++'s whole locale machinery into the PS5 image, which must fit in the few MiB
// GTA VI leaves free.
bool ReadLines(const std::string& path, std::vector<std::string>& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string line;
    char buf[512];
    bool any = false;
    while (std::fgets(buf, sizeof(buf), f)) {
        line += buf;
        any = true;
        if (!line.empty() && line.back() == '\n') {
            line.pop_back();
            out.push_back(std::move(line));
            line.clear();
            any = false;
        }
    }
    if (any) out.push_back(std::move(line));
    std::fclose(f);
    return true;
}

// Unattended test: shvi\trainer_autorun.txt, one step per line: "<seconds> <feature id> [on|off|number]".
// Seconds count from the first frame in which the player ped exists. Each step and a status line every
// ten seconds go to shvi.log, so a run can be judged from the log alone.
struct AutoStep {
    float at = 0;
    std::string id, arg;
    bool done = false;
};
std::vector<AutoStep> LoadAutorun(const std::string& shviDir) {
    std::vector<AutoStep> steps;
    std::vector<std::string> lines;
    ReadLines(shviDir + "trainer_autorun.txt", lines);
    for (const std::string& line : lines) {
        if (line.empty() || line[0] == '#') continue;
        AutoStep st;
        char id[96] = {}, arg[64] = {};
        if (std::sscanf(line.c_str(), "%f %95s %63s", &st.at, id, arg) >= 2) {
            st.id = id;
            st.arg = arg;
            steps.push_back(st);
        }
    }
    return steps;
}

// One autorun or command step: a feature id with an optional value, or a settings pseudo step. Logs what it did.
void RunStep(trainer::Trainer& t, const std::string& id, const std::string& arg, const char* when) {
    char b[320];
    if (id == "settings.experimental") {
        t.settings.allowExperimental = arg != "off";
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s experimental features %s", when, t.settings.allowExperimental ? "allowed" : "locked");
        shvi::api()->log(b);
        return;
    }
    if (id == "settings.pintask") { t.settings.pinTask = arg != "off"; return; }
    if (id == "settings.runblocked") {
        t.settings.runBlocked = arg != "off";
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s blocked features %s", when, t.settings.runBlocked ? "allowed" : "off");
        shvi::api()->log(b);
        return;
    }
    // "spawn.ped cs_mandy", "spawn.ped 0xD7C0CDFF" (the name's joaat), "spawn.vehicle sultan", "spawn.object <name>"
    if (!arg.empty() && (id == "spawn.ped" || id == "spawn.vehicle" || id == "spawn.object")) {
        bool ok = t.SpawnNearby(id, arg);
        std::snprintf(b, sizeof(b), "trainer: %s %s %s -> %s", when, id.c_str(), arg.c_str(), ok ? "requested" : "refused");
        shvi::api()->log(b);
        return;
    }
    trainer::Feature* f = t.Find(id);
    if (!f) {
        std::snprintf(b, sizeof(b), "trainer: %s %s: no such feature", when, id.c_str());
        shvi::api()->log(b);
        return;
    }
    if (f->kind == trainer::Kind::Toggle) f->on = arg != "off";
    else if ((f->kind == trainer::Kind::Int || f->kind == trainer::Kind::Choice) && !arg.empty()) f->i = std::atoi(arg.c_str());
    else if (f->kind == trainer::Kind::Float && !arg.empty()) f->f = static_cast<float>(std::atof(arg.c_str()));
    bool ok = t.Activate(*f);
    std::snprintf(b, sizeof(b), "trainer: %s %s %s -> %s%s%s", when, id.c_str(), arg.c_str(), ok ? "called" : "refused",
                  f->available ? "" : " missing ", f->available ? "" : f->missing.c_str());
    shvi::api()->log(b);
}

// "call NAME arg..." in a command file: one native by name, for read-backs while testing a feature. Arguments:
// ped / veh (the player's ped or vehicle, two cells), nveh / nped (the nearest other vehicle or ped), last (the
// entity spawned last), i:N, u:HEX, f:X, b:0|1, h:NAME (the name's joaat), and vectors (two cells each): here (the
// player's position), ahead:D (D metres ahead of the player), v:X,Y,Z. Logs the first two return cells, and the
// result as a vector.
void CallNative(trainer::Trainer& t, const std::string& line) {
    char name[96] = {};
    int used = 0;
    if (std::sscanf(line.c_str(), "call %95s%n", name, &used) < 1) return;
    const shvi_api* a = shvi::api();
    std::uint64_t hash = shvi_engine_hash(name);
    char b[320];
    if (!a->native_exists || !a->native_exists(hash)) {
        std::snprintf(b, sizeof(b), "trainer: call %s: not bound", name);
        a->log(b);
        return;
    }
    // Every argument is worked out first: the tokens that look something up call natives themselves.
    std::vector<std::uint64_t> cells;
    auto pushRef = [&](const trainer::Ref& r) { cells.push_back(r.lo); cells.push_back(r.hi); };
    auto pushVec = [&](const trainer::Vec3& v) { cells.push_back(trainer::PackXY(v)); cells.push_back(shvi_f2u(v.z)); };
    const char* p = line.c_str() + used;
    for (char tok[64]; std::sscanf(p, "%63s%n", tok, &used) == 1; p += used) {
        std::string s = tok;
        const auto& c = t.Context();
        if (s == "ped") pushRef(c.ped);
        else if (s == "veh") pushRef(c.veh);
        else if (s == "nveh") pushRef(t.NearestEntity(SHVI_ENTITY_VEHICLE));
        else if (s == "nped") pushRef(t.NearestEntity(SHVI_ENTITY_PED));
        else if (s == "last") pushRef(t.LastSpawned());
        else if (s == "&buf") {  // a 32-byte scratch buffer that stays between calls, for out and in-out arguments
            static std::uint64_t buf[4];
            cells.push_back(shvi_p2u(buf));
        }
        else if (s == "&last" || s == "&nveh" || s == "&nped") {  // the address of a reference, as the DELETE_* natives take it
            static trainer::Ref held;
            held = s == "&last" ? t.LastSpawned() : t.NearestEntity(s == "&nveh" ? SHVI_ENTITY_VEHICLE : SHVI_ENTITY_PED);
            cells.push_back(shvi_p2u(&held));
        }
        else if (s == "here") pushVec(t.PlayerPosition(0.0f));
        else if (s.rfind("ahead:", 0) == 0) pushVec(t.PlayerPosition(static_cast<float>(std::atof(s.c_str() + 6))));
        else if (s.rfind("v:", 0) == 0) {
            float x = 0, y = 0, z = 0;
            std::sscanf(s.c_str() + 2, "%f,%f,%f", &x, &y, &z);
            pushVec(trainer::V(x, y, z));
        } else if (s.rfind("h:", 0) == 0) cells.push_back(trainer::HashName32(s.c_str() + 2));
        else if (s.rfind("i:", 0) == 0) cells.push_back(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::atoll(s.c_str() + 2))));
        else if (s.rfind("u:", 0) == 0) cells.push_back(std::strtoull(s.c_str() + 2, nullptr, 16));
        else if (s.rfind("f:", 0) == 0) cells.push_back(shvi_f2u(static_cast<float>(std::atof(s.c_str() + 2))));
        else if (s.rfind("b:", 0) == 0) cells.push_back(std::atoi(s.c_str() + 2) ? 1 : 0);
    }
    a->native_init(hash);
    for (std::uint64_t v : cells) a->native_push64(v);
    const std::uint64_t* r = a->native_call();
    const trainer::Vec3 rv = shvi::nativedb::detail::ret<trainer::Vec3>(r);
    std::snprintf(b, sizeof(b), "trainer: call %s -> 0x%llX 0x%llX (float %.3f, int %d, vector %.2f %.2f %.2f)", line.c_str() + 5,
                  (unsigned long long)r[0], (unsigned long long)r[1], shvi_u2f(r[0]), static_cast<int>(static_cast<std::int32_t>(r[0])),
                  rv.x, rv.y, rv.z);
    a->log(b);
}

// Commands for a test run: shvi\trainer_cmd.txt, one "<feature id> [on|off|number]" per line, read and deleted
// when it appears. "wait <ms>" pauses between lines; "call ..." calls a native (CallNative). Nothing happens while
// the file does not exist.
struct CommandFile {
    std::string path;
    std::vector<std::pair<std::string, std::string>> queue;
    std::uint32_t lastPoll = 0, resumeAt = 0;
    void Step(trainer::Trainer& t, std::uint32_t now) {
        if (queue.empty() && now - lastPoll > 500) {
            lastPoll = now;
            std::vector<std::string> lines;
            if (!ReadLines(path, lines)) return;
            for (std::string& line : lines) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                char id[96] = {}, arg[64] = {};
                if (line.rfind("call ", 0) == 0) queue.emplace_back("call", line);
                else if (std::sscanf(line.c_str(), "%95s %63s", id, arg) >= 1) queue.emplace_back(id, arg);
            }
            std::remove(path.c_str());
        }
        while (!queue.empty() && now >= resumeAt) {
            auto [id, arg] = queue.front();
            queue.erase(queue.begin());
            if (id == "wait") { resumeAt = now + static_cast<std::uint32_t>(std::atoi(arg.c_str())); return; }
            if (id == "call") { CallNative(t, arg); continue; }
            RunStep(t, id, arg, "cmd");
        }
    }
};

void ScriptMain(void*) {
    using namespace shvi;
    trainer::Trainer t;
    ui::Style style;
    style.maxVisible = 16;
    vi::EngineBackend backend;

    // The shvi folder, from this plugin's own path (<game>\shvi\plugins\trainer.asi, or /data/shvi/ on
    // PS5). Not from the process exe: under a host such as VIctory that is the host's exe, not the game's.
    std::string shviDir;
    {
        char dir[1024] = {};
        shvi_mod_data_dir(dir, sizeof(dir));
        shviDir = dir;
    }
    // Optional: shvi\trainer_names.txt, more model names (one per line) than the built-in ped and vehicle tables,
    // so those models are known by name and by joaat too. samples/trainer/trainer_names_objects.txt is such a list.
    {
        std::vector<std::string> names;
        ReadLines(shviDir + "trainer_names.txt", names);
        t.AddModelNames(names);
        if (!names.empty()) {
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: %zu extra model name(s) from trainer_names.txt", t.Names().ExtraCount());
            api()->log(b);
        }
    }
    // Optional model list for the spawner: shvi\trainer_models.txt, one model per line: a name, the joaat of a
    // known name, the 64-bit key, or "name  0xKEY".
    {
        std::vector<std::string> lines, models;
        ReadLines(shviDir + "trainer_models.txt", lines);
        for (std::string& line : lines) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (!line.empty()) models.push_back(line);
        }
        t.SetModelList(models);
        t.SetModelFile(shviDir + "trainer_models.txt");
    }

    Previews previews(shviDir);
    std::vector<AutoStep> autorun = LoadAutorun(shviDir);
    CommandFile commands;
    commands.path = shviDir + "trainer_cmd.txt";
    std::uint32_t worldSince = 0, lastStatusLog = 0;
    if (!autorun.empty()) {
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: autorun with %zu step(s)", autorun.size());
        api()->log(b);
    }

    auto menu = std::make_unique<ui::Menu>("VI TRAINER");
    std::uint32_t lastRefresh = 0;
    bool built = false, lastExperimental = t.settings.allowExperimental;
    int lastUsable = -1, keyLog = 0;

    api()->log("trainer: started, F4 opens the menu");
    for (;;) {
        // The host binds its native table once the game is ready; look again every two seconds and
        // rebuild the menu when what is usable changed.
        std::uint32_t now = NowMs();
        if (!built || t.menuDirty || now - lastRefresh > 2000 || lastExperimental != t.settings.allowExperimental) {
            lastRefresh = now;
            t.Refresh();
            int usable = 0;
            for (auto& f : t.Features()) usable += t.Usable(f) ? 1 : 0;
            if (!built || t.menuDirty || usable != lastUsable || lastExperimental != t.settings.allowExperimental) {
                t.menuDirty = false;
                bool wasOpen = built && menu->IsOpen();
                std::vector<int> path = built ? menu->Path() : std::vector<int>{};
                menu = std::make_unique<ui::Menu>("VI TRAINER");
                t.BuildMenu(*menu);
                menu->RestorePath(path);
                menu->SetOpen(wasOpen);
                if (usable != lastUsable) t.LogAvailability();
                lastUsable = usable;
                lastExperimental = t.settings.allowExperimental;
                built = true;
            }
        }

        t.SetNoclipInput(static_cast<float>(g_forward.load() - g_back.load()));
        t.Tick();

        if (!autorun.empty() && trainer::Valid(t.Context().ped)) {
            if (!worldSince) {
                worldSince = now;
                api()->log("trainer: autorun clock started (player ped exists)");
            }
            float secs = (now - worldSince) / 1000.0f;
            if (now - lastStatusLog > 10000) {
                lastStatusLog = now;
                api()->log(("trainer: status " + t.Status()).c_str());
            }
            for (auto& st : autorun) {
                if (st.done || secs < st.at) continue;
                st.done = true;
                char when[32];
                std::snprintf(when, sizeof(when), "autorun t=%.0fs", secs);
                RunStep(t, st.id, st.arg, when);
            }
        }
        if (trainer::Valid(t.Context().ped)) commands.Step(t, now);

        for (ui::Action a; (a = g_input.Pop()) != ui::Action::None;) {
            menu->Handle(a);
            if (keyLog < 60) {  // the first key actions of a session, so a run shows the menu works from the keyboard
                ++keyLog;
                static const char* const kNames[] = {"none", "open", "up", "down", "left", "right", "select", "back"};
                const auto& items = menu->Current().Items();
                int cur = menu->Cursor();
                char b[256];
                std::snprintf(b, sizeof(b), "trainer: key %s -> menu %s, page '%s', item %d of %zu '%s'", kNames[static_cast<int>(a)],
                              menu->IsOpen() ? "open" : "closed", menu->Current().Title().c_str(), cur, items.size(),
                              cur >= 0 && cur < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(cur)].label.c_str() : "");
                api()->log(b);
            }
        }
        if (menu->IsOpen()) {  // keep the menu keys and the pad's d-pad/A/B from the game too
            vi::DisableMenuControls();
            shvi::input_block(SHVI_INPUT_BLOCK_KEYBOARD | SHVI_INPUT_BLOCK_PAD_NAV);
        }

        if ((t.settings.showStatus || t.HasNotice()) && !t.Status().empty()) {  // a small dark pill at the top left
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = t.Status();
            d.scale = 0.25f;
            d.font = ui::font::Bold;
            d.color = {235, 235, 240, 255};
            const float padX = 0.006f, h = 0.026f;
            bg.kind = ui::DrawCmd::Rect;
            bg.x = 0.008f;
            bg.y = 0.010f;
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2 * padX;
            bg.h = h;
            bg.color = {0, 0, 0, 170};
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            ui::DrawCmd edge = bg;
            edge.w = 0.0018f;
            edge.color = style.accent;
            backend.Draw(bg);
            backend.Draw(edge);
            backend.Draw(d);
        }
        if (const trainer::ModelKey model = t.PreviewModel(*menu)) {
            if (const std::uint32_t picture = previews.Get(model, t.Names().Name(model))) {
                // Left of the menu panel; height 0 keeps the picture's shape.
                const float w = 0.215f;
                shvi::draw_image(picture, style.x - 0.006f - w, style.y, w, 0.0f);
            }
        }
        ui::Submit(backend, menu->Layout(style));
        wait(0);
    }
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    shvi::api() = a;
    int rc = a->keyboard_register(&OnKey, &g_input);
    if (rc != SHVI_OK) return rc;
    return a->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr);
}
