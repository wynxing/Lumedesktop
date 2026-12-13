#include "core/widget/widget_descriptor.h"
#include <cctype>

namespace lume::widget {
namespace {

constexpr std::array<WidgetDescriptor, 13> kDescriptors{{
    {WidgetKind::Clock,        "clock",         "ui-preferences.json",          L"Lume \u65f6\u949f",     {400, 190, 152, 152, 720, 720},  16, false, true,  true,  true,  true},
    {WidgetKind::Calendar,     "calendar",      "calendar-preferences.json",    L"Lume \u65e5\u5386",     {400, 190, 320, 152, 720, 720},  16, false, true,  true,  true,  true},
    {WidgetKind::TodayTodo,    "today-todo",    "today-todo-preferences.json",  L"Lume \u4eca\u65e5\u5f85\u529e", {400, 190, 220, 152, 720, 720}, 1, true, true, true, false, false},
    {WidgetKind::Performance,  "performance",   "performance-preferences.json", L"Lume \u6027\u80fd",     {400, 190, 152, 152, 720, 720}, 16, true, true, true, false, true},
    {WidgetKind::Spectrum,     "spectrum",      "spectrum-preferences.json",    L"Lume \u97f3\u9891\u9891\u8c31", {880, 300, 200, 60, 2640, 600}, 16, true, false, true, true, true},
    {WidgetKind::Pomodoro,     "pomodoro",      "pomodoro-preferences.json",    L"Lume \u756a\u8304\u949f",   {400, 190, 152, 152, 720, 720},  16, true,  true,  true,  true,  true},
    {WidgetKind::Countdown,    "countdown",     "countdown-preferences.json",   L"Lume \u5012\u6570\u65e5",   {400, 190, 152, 152, 720, 720},  16, true,  true,  false, true,  true},
    {WidgetKind::Moments,      "moments",       "moments-preferences.json",     L"Lume \u65f6\u5149",     {400, 190, 152, 152, 720, 720},  16, true,  true,  false, true,  true},
    {WidgetKind::Weather,      "weather",       "weather-preferences.json",     L"Lume \u5929\u6c14",     {400, 190, 320, 152, 720, 720},  16, true,  true,  false, true,  true},
    {WidgetKind::Almanac,      "almanac",       "almanac-preferences.json",     L"Lume \u9ec4\u5386",     {400, 190, 320, 152, 720, 720},  16, true,  true,  false, false, true},
    {WidgetKind::Organizer,    "organizer",     "organizer-preferences.json",   L"Lume \u684c\u9762\u6536\u7eb3", {420, 392, 120, 44, 1200, 720, true}, 32, false, true, true, false, true},
    {WidgetKind::MusicDesktop, "music-desktop", "music-widget.json",            L"Lume \u97f3\u4e50\u6302\u4ef6", {320, 152, 320, 152, 720, 720}, 16, false, true, true, true, true},
    {WidgetKind::Notes,        "notes",         "notes-widget.json",            L"Lume \u4fbf\u7b7e",     {280, 260, 220, 160, 720, 720},  1,  false, true,  false, false, false},
}};

bool EqualAsciiFold(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool StartsWithAsciiFold(std::string_view text, std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && EqualAsciiFold(text.substr(0, prefix.size()), prefix);
}

}  // namespace

const std::array<WidgetDescriptor, 13>& AllWidgetDescriptors() noexcept {
    return kDescriptors;
}

const WidgetDescriptor& DescriptorFor(WidgetKind kind) noexcept {
    const auto index = static_cast<std::size_t>(kind);
    return kDescriptors[index < kDescriptors.size() ? index : 0];
}

const WidgetDescriptor* FindWidgetDescriptor(std::string_view id) noexcept {
    for (const auto& descriptor : kDescriptors) {
        if (descriptor.id == id) return &descriptor;
    }
    return nullptr;
}

bool IsKnownWidgetFileName(std::string_view fileName) noexcept {
    if (fileName.empty()) return false;
    for (const auto& descriptor : kDescriptors) {
        const auto base = descriptor.legacyFile;
        if (!StartsWithAsciiFold(fileName, base)) continue;
        if (fileName.size() == base.size() || fileName[base.size()] == '.') return true;
    }
    return false;
}

}  // namespace lume::widget
