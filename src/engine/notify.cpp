// GENERIC. See notify.h.
#include "notify.h"

#include "shvi/ui.hpp"

#include <algorithm>
#include <chrono>

namespace shvi::toast {
namespace {

std::uint64_t SteadyMs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// One line, at most kMaxBytes, never split inside a UTF-8 sequence.
std::string Clean(std::string_view in) {
    std::string s(in.substr(0, std::min(in.size(), kMaxBytes)));
    if (in.size() > kMaxBytes) {
        std::size_t end = s.size();
        while (end > 0 && (static_cast<unsigned char>(s[end - 1]) & 0xC0) == 0x80) --end;  // continuation bytes
        if (end > 0 && static_cast<unsigned char>(s[end - 1]) >= 0xC0) --end;               // their lead byte
        s.resize(end);
    }
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    return s;
}

}  // namespace

Queue::Queue() : Queue(&SteadyMs) {}
Queue::Queue(Clock clock) : clock_(std::move(clock)) {}

void Queue::Push(std::string_view utf8, std::int32_t durationMs) {
    std::string text = Clean(utf8);
    if (text.find_first_not_of(' ') == std::string::npos) return;
    const std::uint32_t ms = durationMs <= 0 ? kDefaultMs : std::min(static_cast<std::uint32_t>(durationMs), kMaxMs);
    std::lock_guard<std::mutex> lock(mu_);
    const std::uint64_t now = clock_();
    if (entries_.size() >= kMaxShown) entries_.erase(entries_.begin(), entries_.end() - (kMaxShown - 1));
    entries_.push_back({std::move(text), now + ms, ms});
}

std::vector<Queue::Shown> Queue::Visible() {
    std::lock_guard<std::mutex> lock(mu_);
    const std::uint64_t now = clock_();
    std::erase_if(entries_, [&](const Entry& e) { return now >= e.until; });
    std::vector<Shown> out;
    out.reserve(entries_.size());
    for (const Entry& e : entries_) {
        const std::uint64_t left = e.until - now;
        // A notification shorter than the fade fades over its whole life.
        const std::uint64_t fade = std::min<std::uint64_t>(kFadeMs, e.durationMs);
        float alpha = left < fade ? static_cast<float>(left) / static_cast<float>(fade) : 1.0f;
        out.push_back({e.text, alpha});
    }
    return out;
}

bool Queue::Draw(draw::DrawList& list) {
    const std::vector<Shown> shown = Visible();
    if (shown.empty()) return false;
    const ui::Style st;  // the overlay's text metrics and a 16:9 screen: close enough to size a panel
    const float maxText = kMaxWidth - kStripe - 2 * kPadX;
    const float lineH = kTextScale * st.textHeight;
    float y = kBottom - kHeight;
    for (auto it = shown.rbegin(); it != shown.rend(); ++it, y -= kHeight + kGap) {  // newest at the bottom
        const std::string text = ui::FitText(it->text, maxText, kTextScale, draw::kFontRegular, st);
        const float w = kStripe + 2 * kPadX + ui::TextWidth(text, kTextScale, draw::kFontRegular, st);
        list.AddRect(kLeft, y, w, kHeight, Fade(kPanel, it->alpha));
        list.AddRect(kLeft, y, kStripe, kHeight, Fade(kAccent, it->alpha));
        list.AddText(text, kLeft + kStripe + kPadX, y + (kHeight - lineH) * 0.5f, kTextScale, Fade(kText, it->alpha),
                     0, draw::kFontRegular);
    }
    return true;
}

void Queue::Clear() {
    std::lock_guard<std::mutex> lock(mu_);
    entries_.clear();
}

Queue& Default() {
    static Queue q;
    return q;
}

std::uint32_t Fade(std::uint32_t rgba, float alpha) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const auto a = static_cast<std::uint32_t>(static_cast<float>(rgba & 0xFF) * alpha + 0.5f);
    return (rgba & 0xFFFFFF00u) | a;
}

}  // namespace shvi::toast
