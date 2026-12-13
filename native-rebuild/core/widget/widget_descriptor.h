#pragma once
#include "core/widget/widget_preferences.h"
#include <array>
#include <cstddef>
#include <string_view>

namespace lume::widget {

enum class WidgetKind {
    Clock,
    Calendar,
    TodayTodo,
    Performance,
    Spectrum,
    Pomodoro,
    Countdown,
    Moments,
    Weather,
    Almanac,
    Organizer,
    MusicDesktop,
    Notes,
};

// Metadata for all 13 desktop widgets hosted by LumeShell. Used by the shared
// bundle store and widget shell so per-widget classes avoid duplicated constants.
struct WidgetDescriptor {
    WidgetKind kind;
    std::string_view id;
    std::string_view legacyFile;
    std::wstring_view windowTitle;
    Limits limits;
    std::size_t maxInstances;
    bool usesWidgetShell;
    bool supportsGlass;
    bool supportsColor;
    bool supportsStyle;
    bool multiInstance;
};

const std::array<WidgetDescriptor, 13>& AllWidgetDescriptors() noexcept;
const WidgetDescriptor& DescriptorFor(WidgetKind kind) noexcept;
const WidgetDescriptor* FindWidgetDescriptor(std::string_view id) noexcept;
bool IsKnownWidgetFileName(std::string_view fileName) noexcept;

}  // namespace lume::widget
