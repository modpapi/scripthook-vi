// Host tests for the Scaleform scene builder (platforms/ps5/runtime/draw_scaleform.h). A recording
// backend stands in for the game's GFx HUD API, so the rect->Sprite and text->TextField translation,
// the member/method calls and the htmlText markup are all checked without a console.
#include "draw_scaleform.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
            ++g_fail;                                                  \
        }                                                              \
    } while (0)

using namespace shvi;
using namespace shvi::ps5;

// Records every backend call as a readable line, and models object handles so GetMember/AddChild
// reference real created objects.
class RecordBackend final : public GfxBackend {
public:
    std::vector<std::string> log;
    bool noRoot = false;

    int Root() override { return noRoot ? -1 : newObj("root"); }
    int Create(GfxClass cls) override {
        int h = newObj(cls == GfxClass::TextField ? "TextField" : "Sprite");
        line("Create %s -> #%d", kind_[h].c_str(), h);
        return h;
    }
    int GetMember(int obj, const char* member) override {
        int h = newObj(member);
        line("GetMember #%d.%s -> #%d", obj, member, h);
        return h;
    }
    void SetNumber(int obj, const char* member, double value) override {
        line("SetNumber #%d.%s = %g", obj, member, value);
    }
    void SetString(int obj, const char* member, const char* value) override {
        line("SetString #%d.%s = %s", obj, member, value);
    }
    void Invoke(int obj, const char* method, const double* args, int n) override {
        std::string a;
        for (int i = 0; i < n; ++i) {
            char b[48];
            // integral values as plain integers (so a packed colour isn't shown in %g scientific form)
            if (args[i] == (double)(long long)args[i])
                std::snprintf(b, sizeof(b), "%s%lld", i ? "," : "", (long long)args[i]);
            else
                std::snprintf(b, sizeof(b), "%s%g", i ? "," : "", args[i]);
            a += b;
        }
        line("Invoke #%d.%s(%s)", obj, method, a.c_str());
    }
    void AddChild(int parent, int child) override { line("AddChild #%d << #%d", parent, child); }

    bool has(const char* substr) const {
        for (auto& l : log)
            if (l.find(substr) != std::string::npos) return true;
        return false;
    }
    int count(const char* substr) const {
        int n = 0;
        for (auto& l : log)
            if (l.find(substr) != std::string::npos) ++n;
        return n;
    }

private:
    std::vector<std::string> kind_;
    int newObj(const char* k) {
        kind_.emplace_back(k);
        return static_cast<int>(kind_.size()) - 1;
    }
    void line(const char* fmt, ...) {
        char buf[256];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        log.emplace_back(buf);
    }
};

static draw::Item Rect(float x, float y, float w, float h, std::uint32_t rgba) {
    draw::Item it;
    it.kind = draw::Item::Kind::Rect;
    it.x = x; it.y = y; it.w = w; it.h = h; it.rgba = rgba;
    return it;
}
static draw::Item Text(const char* s, float x, float y, float scale, std::uint32_t rgba, int align) {
    draw::Item it;
    it.kind = draw::Item::Kind::Text;
    it.x = x; it.y = y; it.scale = scale; it.rgba = rgba; it.align = align; it.text = s;
    return it;
}

static void test_rect(void) {
    RecordBackend b;
    draw::Frame f = {Rect(0.1f, 0.2f, 0.5f, 0.25f, 0x204080FFu)};
    int n = BuildScaleformScene(f, b, 1920, 1080);
    CHECK(n == 1);
    CHECK(b.has("Create Sprite"));
    CHECK(b.has("GetMember #1.graphics"));
    // beginFill(color=0x204080, alpha=1); drawRect(192,216,960,270); endFill()
    CHECK(b.has("beginFill(2113664,1)"));
    CHECK(b.has("drawRect(192,216,960,270)"));
    CHECK(b.has("endFill()"));
    CHECK(b.has("AddChild #0 << #1"));
}

static void test_rect_alpha_and_skip(void) {
    RecordBackend b;
    // a fully transparent rect is skipped
    draw::Frame f = {Rect(0, 0, 1, 1, 0xFFFFFF00u)};
    CHECK(BuildScaleformScene(f, b, 1920, 1080) == 0);
    CHECK(b.log.empty() || !b.has("Create"));

    RecordBackend b2;
    // half-alpha rect: alpha 0.5 passed to beginFill
    draw::Frame f2 = {Rect(0, 0, 0.1f, 0.1f, 0x00000080u)};
    CHECK(BuildScaleformScene(f2, b2, 1000, 1000) == 1);
    CHECK(b2.has("beginFill(0,0.50"));  // 128/255 ~= 0.502

    RecordBackend b3;
    // an image (ABI 1.11 draw_image) has no Scaleform form: skipped, the rect after it still drawn
    draw::Frame f3 = {Rect(0, 0, 1, 1, 0xFFFFFFFFu), Rect(0, 0, 0.1f, 0.1f, 0x000000FFu)};
    f3[0].kind = draw::Item::Kind::Image;
    f3[0].texture = 7;
    CHECK(BuildScaleformScene(f3, b3, 1000, 1000) == 1);
    CHECK(b3.has("drawRect(0,0,100,100)"));
}

static void test_text(void) {
    RecordBackend b;
    draw::Frame f = {Text("Hi", 0.5f, 0.1f, 0.35f, 0xFFCC00FFu, 1)};
    int n = BuildScaleformScene(f, b, 1920, 1080);
    CHECK(n == 1);
    CHECK(b.has("Create TextField"));
    CHECK(b.has("SetNumber #1.x = 960"));
    CHECK(b.has("SetNumber #1.y = 108"));
    CHECK(b.has("SetString #1.autoSize = center"));
    CHECK(b.has("SetString #1.htmlText = "));
    CHECK(b.has("AddChild #0 << #1"));
    // the htmlText carries the colour and centre alignment
    CHECK(b.has("color='#FFCC00'"));
    CHECK(b.has("align='center'"));
    CHECK(b.has(">Hi<"));
}

static void test_text_skips(void) {
    RecordBackend b;
    // empty text and zero-alpha text are skipped
    draw::Frame f = {Text("", 0.5f, 0.1f, 0.35f, 0xFFFFFFFFu, 0),
                     Text("x", 0.5f, 0.2f, 0.35f, 0xFFFFFF00u, 0)};
    CHECK(BuildScaleformScene(f, b, 1920, 1080) == 0);
}

static void test_no_root(void) {
    RecordBackend b;
    b.noRoot = true;
    draw::Frame f = {Rect(0, 0, 1, 1, 0xFFFFFFFFu), Text("x", 0, 0, 1, 0xFFFFFFFFu, 0)};
    CHECK(BuildScaleformScene(f, b, 1920, 1080) == 0);
    CHECK(!b.has("Create"));
}

static void test_html_escaping(void) {
    char out[256];
    int len = BuildHtmlText(out, sizeof(out), "a<b>&c", 24.0f, 0x112233FFu, 2);
    CHECK(len == (int)std::strlen(out));
    CHECK(std::strstr(out, "a&lt;b&gt;&amp;c") != nullptr);
    CHECK(std::strstr(out, "size='24'") != nullptr);
    CHECK(std::strstr(out, "color='#112233'") != nullptr);
    CHECK(std::strstr(out, "align='right'") != nullptr);

    // truncation: tiny buffer stays NUL-terminated and reports the full length
    char small[8];
    int full = BuildHtmlText(small, sizeof(small), "hello", 12.0f, 0xFFFFFFFFu, 0);
    CHECK(small[7] == '\0');
    CHECK(full > 7);
}

static void test_full_frame(void) {
    RecordBackend b;
    // a typical menu frame: a background rect, a title, two rows
    draw::Frame f = {
        Rect(0.3f, 0.2f, 0.4f, 0.5f, 0x101018E0u),
        Text("ScriptHook VI", 0.5f, 0.22f, 0.5f, 0xFFFFFFFFu, 1),
        Text("Spawn Vehicle", 0.32f, 0.30f, 0.35f, 0xFFFFFFFFu, 0),
        Text("Teleport", 0.32f, 0.36f, 0.35f, 0xA0A0A0FFu, 0),
    };
    int n = BuildScaleformScene(f, b, 1920, 1080);
    CHECK(n == 4);
    CHECK(b.count("Create Sprite") == 1);
    CHECK(b.count("Create TextField") == 3);
    CHECK(b.count("AddChild #0 <<") == 4);
}

int main(void) {
    test_rect();
    test_rect_alpha_and_skip();
    test_text();
    test_text_skips();
    test_no_root();
    test_html_escaping();
    test_full_frame();
    if (g_fail) {
        std::printf("%d scaleform test(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all scaleform tests passed\n");
    return 0;
}
