#include "platform/windows/native_ui/native_page_model.h"

#include "vendor/nlohmann/json.hpp"

#include <windows.h>

#include <algorithm>
#include <cwctype>

namespace lume::platform::windows::native_ui {
namespace {

using Json = nlohmann::json;

std::wstring WideField(const Json& obj, const char* key, const std::wstring& fallback = {}) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_string()) return NativePageModel::Utf8ToWide(v.get_ref<const std::string&>());
    return fallback;
}

std::string StrField(const Json& obj, const char* key, const std::string& fallback = {}) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_string()) return v.get<std::string>();
    return fallback;
}

bool BoolField(const Json& obj, const char* key, bool fallback = false) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_boolean()) return v.get<bool>();
    return fallback;
}

int IntField(const Json& obj, const char* key, int fallback = 0) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_number_integer()) return v.get<int>();
    if (v.is_number()) return static_cast<int>(v.get<double>());
    return fallback;
}

double DoubleField(const Json& obj, const char* key, double fallback = 0.0) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_number()) return v.get<double>();
    return fallback;
}

std::uint64_t UintField(const Json& obj, const char* key, std::uint64_t fallback = 0) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_number_unsigned()) return v.get<std::uint64_t>();
    if (v.is_number_integer() && v.get<std::int64_t>() >= 0) return static_cast<std::uint64_t>(v.get<std::int64_t>());
    return fallback;
}

MusicTrackItem ParseTrack(const Json& item) {
    MusicTrackItem track;
    track.id = StrField(item, "id");
    track.title = WideField(item, "title");
    track.artist = WideField(item, "artist");
    track.album = WideField(item, "album");
    track.artwork = WideField(item, "artwork");
    if (track.artwork.empty()) track.artwork = WideField(item, "coverUrl");
    track.duration = DoubleField(item, "duration", 0.0);
    track.vipRequired = BoolField(item, "vipRequired", false);
    track.membershipBadge = WideField(item, "membershipBadge");
    return track;
}

std::vector<MusicTrackItem> ParseTrackList(const Json& arr) {
    std::vector<MusicTrackItem> out;
    if (!arr.is_array()) return out;
    out.reserve(arr.size());
    for (const auto& item : arr) {
        if (!item.is_object()) continue;
        auto track = ParseTrack(item);
        if (!track.id.empty() || !track.title.empty()) out.push_back(std::move(track));
    }
    return out;
}

WallpaperItem ParseWallpaperEntry(const Json& item, bool local) {
    WallpaperItem w;
    w.id = StrField(item, "id");
    w.title = WideField(item, "title");
    w.kind = StrField(item, "kind", "image");
    w.thumbnail = WideField(item, "thumbnail");
    if (w.thumbnail.empty()) w.thumbnail = WideField(item, "thumbnailUrl");
    w.heroThumbnail = WideField(item, "heroThumbnail");
    w.url = WideField(item, "url");
    w.bytes = UintField(item, "bytes");
    w.width = IntField(item, "width");
    w.height = IntField(item, "height");
    w.local = local || !StrField(item, "libraryId").empty();
    w.official = BoolField(item, "official", !local);
    w.missing = BoolField(item, "missing", false);
    w.homeOrder = IntField(item, "homeOrder", 0);
    return w;
}

std::string_view StripStateSuffix(std::string_view type) noexcept {
    constexpr std::string_view suffix = "-state";
    if (type.size() > suffix.size() && type.substr(type.size() - suffix.size()) == suffix) {
        return type.substr(0, type.size() - suffix.size());
    }
    return {};
}

}  // namespace

NativePageModel::NativePageModel() {
    InitDefaultWidgets();
    for (const auto* p : {"netease", "qq", "kugou", "qishui"}) {
        MusicProviderAccount acc;
        acc.provider = p;
        music.accounts.emplace(p, std::move(acc));
    }
}

void NativePageModel::InitDefaultWidgets() {
    widgets = {
        {"clock", L"桌面时钟", L"Clock", L"多种表盘样式与透明材质", L"Multiple dials & glass styles"},
        {"calendar", L"桌面日历", L"Calendar", L"月历视图与日程快速提醒", L"Monthly calendar & schedule cues"},
        {"todayTodo", L"今日待办", L"Today Todo", L"固定在桌面的清单看板", L"Pinned daily checklist widget"},
        {"performance", L"性能监控", L"Performance", L"实时 CPU / GPU / 内存监视器", L"Live CPU, GPU & RAM monitor"},
        {"spectrum", L"音频频谱", L"Audio Spectrum", L"跟随系统声音的动态频谱条", L"Realtime desktop audio visualizer"},
        {"pomodoro", L"番茄专注", L"Pomodoro", L"专注计时与休息节奏提醒", L"Focus timer & break intervals"},
        {"countdown", L"倒计时", L"Countdown", L"重要日程天数追踪", L"Event day countdown"},
        {"moments", L"时光卡片", L"Moments", L"纪念日与照片卡片组件", L"Anniversary & photo card"},
        {"almanac", L"老黄历", L"Almanac", L"传统农历与每日宜忌", L"Lunar calendar & daily notes"},
        {"weather", L"实时天气", L"Weather", L"本地气象与温度预报", L"Local weather & temperature"},
        {"organizer", L"桌面整理", L"Organizer", L"桌面文件分区收纳盒", L"Desktop fence & file organizer"},
        {"dock", L"程序坞", L"Dock", L"Mac 风格图标启动与缩放", L"Bottom launcher dock with magnification"},
        {"dynamicIsland", L"灵动岛", L"Dynamic Island", L"顶部胶囊通知与媒体胶囊", L"Top pill notifications & media status"},
        {"icons", L"图标美化", L"Desktop Icons", L"桌面图标显隐与样式管理", L"Desktop icon visibility & styling"},
        {"taskbar", L"任务栏美化", L"Taskbar", L"任务栏透明与自动隐藏策略", L"Taskbar translucency & auto-hide"},
        {"minimize", L"最小化动画", L"Minimize FX", L"窗口最小化果冻与缩放特效", L"Window minimize animation effects"},
        {"radial", L"环形菜单", L"Radial Menu", L"快捷键呼出快速动作轮盘", L"Hotkey quick-action radial launcher"},
    };
}

std::wstring NativePageModel::Utf8ToWide(std::string_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size();) {
        const auto first = static_cast<unsigned char>(value[index++]);
        std::uint32_t codepoint = 0;
        std::size_t continuation = 0;
        if (first <= 0x7F) {
            codepoint = first;
        } else if ((first & 0xE0) == 0xC0) {
            codepoint = first & 0x1F;
            continuation = 1;
        } else if ((first & 0xF0) == 0xE0) {
            codepoint = first & 0x0F;
            continuation = 2;
        } else if ((first & 0xF8) == 0xF0) {
            codepoint = first & 0x07;
            continuation = 3;
        } else {
            result.push_back(L'\uFFFD');
            continue;
        }
        bool valid = index + continuation <= value.size();
        for (std::size_t part = 0; valid && part < continuation; ++part) {
            const auto next = static_cast<unsigned char>(value[index++]);
            if ((next & 0xC0) != 0x80) valid = false;
            else codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if (!valid || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            result.push_back(L'\uFFFD');
        } else if (codepoint <= 0xFFFF) {
            result.push_back(static_cast<wchar_t>(codepoint));
        } else {
            codepoint -= 0x10000;
            result.push_back(static_cast<wchar_t>(0xD800 | (codepoint >> 10)));
            result.push_back(static_cast<wchar_t>(0xDC00 | (codepoint & 0x3FF)));
        }
    }
    return result;
}

std::string NativePageModel::WideToUtf8(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); ++index) {
        std::uint32_t codepoint = value[index];
        if (codepoint >= 0xD800 && codepoint <= 0xDBFF && index + 1 < value.size()) {
            const auto low = static_cast<std::uint32_t>(value[index + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
                ++index;
            }
        }
        if (codepoint <= 0x7F) {
            result.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FF) {
            result.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else if (codepoint <= 0xFFFF) {
            result.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        } else if (codepoint <= 0x10FFFF) {
            result.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            result.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
    }
    return result;
}

std::wstring_view NativePageModel::Tr(std::wstring_view zhCn, std::wstring_view en,
    std::wstring_view zhTw) const noexcept {
    if (appSettings.language == L"en") return en;
    if (appSettings.language == L"zh-TW" && !zhTw.empty()) return zhTw;
    return zhCn;
}

bool NativePageModel::ContainsCaseInsensitive(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.empty()) return true;
    auto lower = [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); };
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [&](wchar_t a, wchar_t b) { return lower(a) == lower(b); });
    return it != haystack.end();
}

std::vector<WallpaperItem> NativePageModel::MergedWallpapers() const {
    std::unordered_map<std::string, WallpaperItem> byId;
    std::vector<std::string> order;
    for (const auto& item : wallpaper.library) {
        if (item.id.empty()) continue;
        WallpaperItem copy = item;
        copy.local = true;
        copy.liked = wallpaper.likedIds.count(copy.id) != 0;
        if (byId.emplace(copy.id, std::move(copy)).second) order.push_back(item.id);
    }
    for (const auto& item : wallpaper.catalog) {
        if (item.id.empty()) continue;
        auto it = byId.find(item.id);
        if (it != byId.end()) {
            if (it->second.title.empty()) it->second.title = item.title;
            if (it->second.thumbnail.empty()) it->second.thumbnail = item.thumbnail;
            if (it->second.heroThumbnail.empty()) it->second.heroThumbnail = item.heroThumbnail;
            continue;
        }
        WallpaperItem copy = item;
        copy.liked = wallpaper.likedIds.count(copy.id) != 0;
        byId.emplace(copy.id, std::move(copy));
        order.push_back(item.id);
    }

    std::vector<WallpaperItem> result;
    result.reserve(order.size());
    for (const auto& id : order) {
        const auto& item = byId.at(id);
        if (wallpaperFilter == WallpaperFilter::Video && item.kind != "video") continue;
        if (wallpaperFilter == WallpaperFilter::Image && item.kind != "image") continue;
        if (wallpaperFilter == WallpaperFilter::Local && !item.local) continue;
        if (wallpaperFilter == WallpaperFilter::Liked && !item.liked) continue;
        if (!wallpaperSearch.empty() && !ContainsCaseInsensitive(item.title, wallpaperSearch)) continue;
        result.push_back(item);
    }
    return result;
}

WidgetModuleState* NativePageModel::FindWidget(std::string_view id) noexcept {
    for (auto& w : widgets) if (w.id == id) return &w;
    return nullptr;
}

const WidgetModuleState* NativePageModel::FindWidget(std::string_view id) const noexcept {
    for (const auto& w : widgets) if (w.id == id) return &w;
    return nullptr;
}

const MusicProviderAccount* NativePageModel::ActiveProviderAccount() const noexcept {
    auto it = music.accounts.find(music.activeProvider);
    return it == music.accounts.end() ? nullptr : &it->second;
}

void NativePageModel::ApplyNavigate(std::string_view page, std::string_view section) {
    if (page == "home" || page.empty()) {
        activePage = NavPage::Home;
    } else if (page == "wallpaper" || page == "wallpapers") {
        activePage = NavPage::Wallpapers;
    } else if (page == "music") {
        activePage = NavPage::Music;
        if (section == "library") musicTab = MusicSubTab::Library;
        else if (section == "playlists") musicTab = MusicSubTab::Playlists;
        else if (section == "likes") musicTab = MusicSubTab::Likes;
        else if (section == "lyrics") musicTab = MusicSubTab::Lyrics;
    } else if (page == "applicationSettings" || page == "settings") {
        activePage = NavPage::Settings;
        if (section == "user" || section == "account") settingsTab = SettingsSubTab::Account;
        else if (section == "about") settingsTab = SettingsSubTab::About;
        else if (section == "diagnostics" || section == "support") settingsTab = SettingsSubTab::Diagnostics;
        else settingsTab = SettingsSubTab::General;
    } else if (FindWidget(page) != nullptr) {
        activePage = NavPage::Widgets;
        selectedWidgetId = std::string(page);
    }
}

bool NativePageModel::ApplyMessage(std::wstring_view jsonMessage) {
    if (jsonMessage.empty()) return false;
    const auto json = Json::parse(WideToUtf8(jsonMessage), nullptr, false);
    if (json.is_discarded() || !json.is_object()) return false;

    const auto scope = StrField(json, "scope");
    const auto type = StrField(json, "type");

    if (scope == "musicLibrary" && type == "state") {
        music.libraryLoaded = BoolField(json, "loaded", false);
        music.libraryTotal = static_cast<std::size_t>(UintField(json, "total", 0));
        if (json.contains("items")) music.libraryTracks = ParseTrackList(json["items"]);
        else if (json.contains("tracks")) music.libraryTracks = ParseTrackList(json["tracks"]);
        return true;
    }

    if (type == "navigate") {
        ApplyNavigate(StrField(json, "page"), StrField(json, "section"));
        return true;
    }

    if (type == "app-settings-state") {
        appSettings.revision = UintField(json, "revision", appSettings.revision);
        appSettings.language = WideField(json, "language", appSettings.language);
        appSettings.uiTheme = WideField(json, "uiTheme", appSettings.uiTheme);
        appSettings.interfaceScale = std::clamp(IntField(json, "interfaceScale", appSettings.interfaceScale), 50, 75);
        appSettings.balancedMode = BoolField(json, "balancedMode", appSettings.balancedMode);
        appSettings.autostart = BoolField(json, "autostart", appSettings.autostart);
        appSettings.updateReminders = BoolField(json, "updateReminders", appSettings.updateReminders);
        appSettings.dataDirectory = WideField(json, "dataDirectory", appSettings.dataDirectory);
        appSettings.wallpaperDirectory = WideField(json, "wallpaperDirectory", appSettings.wallpaperDirectory);
        appSettings.busy = BoolField(json, "busy", false);
        appSettings.error = WideField(json, "error");
        if (json.contains("gamePrograms") && json["gamePrograms"].is_array()) {
            appSettings.gamePrograms.clear();
            for (const auto& g : json["gamePrograms"]) {
                if (g.is_string()) appSettings.gamePrograms.push_back(Utf8ToWide(g.get_ref<const std::string&>()));
            }
        }
        if (json.contains("update") && json["update"].is_object()) {
            const auto& u = json["update"];
            appSettings.updateStatus = WideField(u, "status", L"idle");
            appSettings.updateVersion = WideField(u, "version");
            appSettings.updateProgress = std::clamp(IntField(u, "progress", 0), 0, 100);
        }
        return true;
    }

    if (type == "app-update-notice") {
        appSettings.updateStatus = WideField(json, "status", appSettings.updateStatus);
        appSettings.updateVersion = WideField(json, "version", appSettings.updateVersion);
        return true;
    }

    if (type == "account-state") {
        account.revision = UintField(json, "revision", account.revision);
        account.status = WideField(json, "status", L"signed-out");
        account.busy = BoolField(json, "busy", false);
        account.error = WideField(json, "error");
        if (json.contains("profile") && json["profile"].is_object()) {
            const auto& p = json["profile"];
            account.id = WideField(p, "id");
            account.displayName = WideField(p, "displayName");
            account.avatarUrl = WideField(p, "avatarUrl");
            account.vip = BoolField(p, "vip", false);
            account.vipExpiresAt = WideField(p, "vipExpiresAt");
            if (accountNameDraft.empty()) accountNameDraft = account.displayName;
        } else {
            account.id.clear();
            account.displayName.clear();
            account.avatarUrl.clear();
            account.vip = false;
            account.vipExpiresAt.clear();
        }
        return true;
    }

    if (type == "wallpaper-state") {
        wallpaper.revision = UintField(json, "revision", wallpaper.revision);
        wallpaper.status = StrField(json, "status", "idle");
        wallpaper.error = WideField(json, "error");
        wallpaper.loadStatus = StrField(json, "loadStatus");
        wallpaper.catalogStatus = StrField(json, "catalogStatus");
        wallpaper.catalogError = WideField(json, "catalogError");
        wallpaper.playerAvailable = BoolField(json, "playerAvailable", wallpaper.playerAvailable);
        wallpaper.pauseFullscreen = BoolField(json, "pauseFullscreen", wallpaper.pauseFullscreen);

        if (json.contains("catalog") && json["catalog"].is_array()) {
            wallpaper.catalog.clear();
            for (const auto& item : json["catalog"]) {
                if (item.is_object()) wallpaper.catalog.push_back(ParseWallpaperEntry(item, false));
            }
        }
        if (json.contains("library") && json["library"].is_array()) {
            wallpaper.library.clear();
            for (const auto& item : json["library"]) {
                if (item.is_object()) wallpaper.library.push_back(ParseWallpaperEntry(item, true));
            }
        }
        if (json.contains("likedIds") && json["likedIds"].is_array()) {
            wallpaper.likedIds.clear();
            for (const auto& id : json["likedIds"]) {
                if (id.is_string()) wallpaper.likedIds.insert(id.get<std::string>());
            }
        }
        if (json.contains("displays") && json["displays"].is_array()) {
            wallpaper.displays.clear();
            for (const auto& d : json["displays"]) {
                if (!d.is_object()) continue;
                WallpaperDisplayState disp;
                disp.idText = StrField(d, "id");
                if (!disp.idText.empty()) {
                    try { disp.id = std::stoull(disp.idText); } catch (...) { disp.id = 0; }
                }
                disp.name = WideField(d, "name");
                disp.width = IntField(d, "width");
                disp.height = IntField(d, "height");
                disp.primary = BoolField(d, "primary", false);
                disp.wallpaperId = StrField(d, "wallpaperId");
                disp.state = StrField(d, "state", "stopped");
                disp.autoPaused = BoolField(d, "autoPaused", false);
                disp.fit = StrField(d, "fit", "cover");
                disp.volume = IntField(d, "volume", 0);
                disp.error = WideField(d, "error");
                wallpaper.displays.push_back(std::move(disp));
            }
            if (wallpaper.selectedDisplayId == 0 && !wallpaper.displays.empty()) {
                for (const auto& d : wallpaper.displays) {
                    if (d.primary) { wallpaper.selectedDisplayId = d.id; break; }
                }
                if (wallpaper.selectedDisplayId == 0) wallpaper.selectedDisplayId = wallpaper.displays.front().id;
            }
        }
        if (json.contains("download") && json["download"].is_object()) {
            const auto& dl = json["download"];
            wallpaper.download.active = BoolField(dl, "active", false);
            wallpaper.download.id = StrField(dl, "id");
            wallpaper.download.progress = IntField(dl, "progress", 0);
            wallpaper.download.bytesReceived = UintField(dl, "bytesReceived", 0);
            wallpaper.download.bytesTotal = UintField(dl, "bytesTotal", 0);
        }
        return true;
    }

    if (type == "wallpaper-progress") {
        wallpaper.download.active = BoolField(json, "active", true);
        wallpaper.download.id = StrField(json, "id", wallpaper.download.id);
        wallpaper.download.progress = IntField(json, "progress", wallpaper.download.progress);
        wallpaper.download.bytesReceived = UintField(json, "bytesReceived", wallpaper.download.bytesReceived);
        wallpaper.download.bytesTotal = UintField(json, "bytesTotal", wallpaper.download.bytesTotal);
        return true;
    }

    if (type == "music-state") {
        music.revision = UintField(json, "revision", music.revision);
        music.session = UintField(json, "session", music.session);
        music.status = StrField(json, "status", "empty");
        music.playing = BoolField(json, "playing", false);
        music.repeat = StrField(json, "repeat", "none");
        music.shuffle = BoolField(json, "shuffle", false);
        music.volume = std::clamp(DoubleField(json, "volume", music.volume), 0.0, 1.0);
        music.muted = BoolField(json, "muted", false);
        music.currentIndex = IntField(json, "currentIndex", -1);
        music.error = WideField(json, "error");
        if (json.contains("timeline") && json["timeline"].is_object()) {
            music.position = DoubleField(json["timeline"], "position", 0.0);
            music.duration = DoubleField(json["timeline"], "duration", 0.0);
        }
        if (json.contains("current") && json["current"].is_object()) {
            music.current = ParseTrack(json["current"]);
            if (music.duration <= 0.0) music.duration = music.current->duration;
            if (music.lyricsTrackId != music.current->id) {
                music.lyricsTrackId.clear();
                music.lyrics.clear();
            }
            if (music.melodyTrackId != music.current->id) {
                music.melodyTrackId.clear();
                music.melody = {};
            }
        } else {
            music.current.reset();
            music.lyricsTrackId.clear();
            music.lyrics.clear();
            music.melodyTrackId.clear();
            music.melody = {};
        }
        if (json.contains("analysis") && json["analysis"].is_object()) {
            const auto& an = json["analysis"];
            music.analysis.energy = DoubleField(an, "energy", 0.0);
            music.analysis.bins.fill(0.0);
            if (an.contains("bins") && an["bins"].is_array()) {
                const auto& arr = an["bins"];
                const std::size_t count = std::min(arr.size(), music.analysis.bins.size());
                for (std::size_t i = 0; i < count; ++i) {
                    if (arr[i].is_number()) music.analysis.bins[i] = arr[i].get<double>();
                }
            }
        } else if (!music.playing) {
            music.analysis = {};
        }
        music.stateTickMs = GetTickCount64();
        if (json.contains("queue")) music.queue = ParseTrackList(json["queue"]);
        if (json.contains("audio") && json["audio"].is_object()) {
            music.requestedQuality = StrField(json["audio"], "requestedQuality", music.requestedQuality);
            music.quality = StrField(json["audio"], "quality", music.quality);
        }
        return true;
    }

    if (type == "music-lyrics") {
        music.lyricsTrackId = StrField(json, "trackId");
        music.lyrics.clear();
        if (json.contains("lines") && json["lines"].is_array()) {
            for (const auto& line : json["lines"]) {
                if (!line.is_object()) continue;
                MusicLyricLine entry;
                entry.startTime = DoubleField(line, "startTime", 0.0);
                entry.endTime = DoubleField(line, "endTime", 0.0);
                entry.fullText = WideField(line, "fullText");
                entry.translation = WideField(line, "translation");
                entry.romanization = WideField(line, "romanization");
                music.lyrics.push_back(std::move(entry));
            }
        }
        return true;
    }

    if (type == "music-score") {
        music.melodyTrackId = StrField(json, "trackId");
        music.melody = {};
        music.melody.hop = DoubleField(json, "hop", 0.02);
        music.melody.tempo = DoubleField(json, "tempo", 0.0);
        music.melody.start = DoubleField(json, "start", 0.0);
        music.melody.end = DoubleField(json, "end", 0.0);
        if (json.contains("pitch") && json["pitch"].is_array()) {
            music.melody.pitch.reserve(json["pitch"].size());
            for (const auto& p : json["pitch"]) {
                if (p.is_number_unsigned()) music.melody.pitch.push_back(static_cast<std::uint16_t>(p.get<std::uint64_t>()));
                else if (p.is_number_integer() && p.get<std::int64_t>() >= 0) music.melody.pitch.push_back(static_cast<std::uint16_t>(p.get<std::int64_t>()));
            }
        }
        if (json.contains("beats") && json["beats"].is_array()) {
            music.melody.beats.reserve(json["beats"].size());
            for (const auto& b : json["beats"]) {
                if (b.is_number()) music.melody.beats.push_back(b.get<double>());
            }
        }
        return true;
    }

    if (type == "music-preferences-state") {
        music.preferencesRevision = UintField(json, "revision", music.preferencesRevision);
        if (json.contains("preferences") && json["preferences"].is_object()) {
            music::MusicPreferences parsed;
            if (music::DecodeMusicPreferences(json["preferences"], parsed)) {
                music.preferences = std::move(parsed);
            }
        }
        return true;
    }

    if (type == "music-provider-account-state") {
        if (json.contains("accounts") && json["accounts"].is_array()) {
            for (const auto& item : json["accounts"]) {
                if (!item.is_object()) continue;
                const auto provider = StrField(item, "provider");
                if (provider.empty()) continue;
                auto& acc = music.accounts[provider];
                acc.provider = provider;
                acc.request = UintField(item, "request", acc.request);
                acc.status = StrField(item, "status", "signed-out");
                acc.phase = StrField(item, "phase");
                acc.userId = WideField(item, "userId");
                acc.displayName = WideField(item, "displayName");
                acc.qrImage = WideField(item, "qrImage");
                acc.qrText = WideField(item, "qrText");
                acc.error = WideField(item, "error");
                acc.avatarUrl = WideField(item, "avatarUrl");
                acc.loginMode = WideField(item, "loginMode");
            }
        }
        return true;
    }

    if (type == "music-online-state") {
        music.onlineStatus = StrField(json, "status", "idle");
        music.onlineAction = StrField(json, "action");
        music.onlineError = WideField(json, "error");
        const auto provider = StrField(json, "provider");
        if (!provider.empty()) music.activeProvider = provider;
        if (json.contains("data") && json["data"].is_object()) {
            const auto& d = json["data"];
            if (music.onlineAction == "home" || d.contains("recommendations")) {
                if (d.contains("recommendations")) music.recommendations = ParseTrackList(d["recommendations"]);
                else if (d.contains("tracks")) music.recommendations = ParseTrackList(d["tracks"]);
            }
            if (d.contains("playlists") && d["playlists"].is_array()) {
                music.playlists.clear();
                for (const auto& p : d["playlists"]) {
                    if (!p.is_object()) continue;
                    MusicCollectionItem col;
                    col.id = StrField(p, "id");
                    col.type = StrField(p, "type", "playlist");
                    col.title = WideField(p, "title");
                    col.artwork = WideField(p, "artwork");
                    if (col.artwork.empty()) col.artwork = WideField(p, "coverUrl");
                    col.trackCount = IntField(p, "trackCount", 0);
                    music.playlists.push_back(std::move(col));
                }
            }
            if (music.onlineAction == "search" && d.contains("tracks")) {
                music.searchResults = ParseTrackList(d["tracks"]);
            } else if (music.onlineAction == "likes" && d.contains("tracks")) {
                music.likes = ParseTrackList(d["tracks"]);
            } else if (music.onlineAction == "playlist" && d.contains("tracks")) {
                music.searchResults = ParseTrackList(d["tracks"]);
            }
        }
        return true;
    }

    if (type == "music-library-state") {
        music.libraryLoaded = BoolField(json, "loaded", false);
        music.libraryTotal = static_cast<std::size_t>(UintField(json, "total", 0));
        if (json.contains("items")) music.libraryTracks = ParseTrackList(json["items"]);
        else if (json.contains("tracks")) music.libraryTracks = ParseTrackList(json["tracks"]);
        return true;
    }

    if (type == "diagnostics-state") {
        if (json.contains("events") && json["events"].is_array()) {
            diagnostics.eventCount = json["events"].size();
        }
        if (json.contains("mismatches") && json["mismatches"].is_array()) {
            diagnostics.mismatchCount = json["mismatches"].size();
        }
        return true;
    }

    if (type == "diagnostic-report-state") {
        diagnostics.reportStatus = WideField(json, "status", L"idle");
        diagnostics.reportSummary = WideField(json, "summary");
        diagnostics.reportError = WideField(json, "error");
        return true;
    }

    const auto widgetKey = StripStateSuffix(type);
    if (!widgetKey.empty()) {
        if (auto* w = FindWidget(widgetKey)) {
            w->enabled = BoolField(json, "enabled", w->enabled);
            w->running = BoolField(json, "running", w->running);
            w->locked = BoolField(json, "locked", w->locked);
            w->material = StrField(json, "material", w->material);
            w->materialStatus = StrField(json, "materialStatus", w->materialStatus);
            w->loadStatus = StrField(json, "loadStatus", w->loadStatus);
            w->error = WideField(json, "error");
            w->width = IntField(json, "width", w->width);
            w->height = IntField(json, "height", w->height);
            w->style = StrField(json, "style", w->style);
            w->color = StrField(json, "color", w->color);
            if (json.contains("scale")) w->scale = IntField(json, "scale", w->scale);
            return true;
        }
    }
    return false;
}

std::wstring NativePageModel::BuildAppSettingsCommand(std::string_view action) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "app-settings"}, {"action", action}}.dump());
}

std::wstring NativePageModel::BuildAppSettingsBoolCommand(std::string_view action, bool value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "app-settings"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildAppSettingsStringCommand(std::string_view action, std::string_view value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "app-settings"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildAppSettingsIntCommand(std::string_view action, int value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "app-settings"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildAppSettingsUintCommand(std::string_view action, unsigned value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "app-settings"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildAccountCommand(std::string_view action,
    std::optional<std::wstring_view> value) {
    Json j{{"version", 1}, {"scope", "account"}, {"action", action}};
    if (value) j["value"] = WideToUtf8(*value);
    return Utf8ToWide(j.dump());
}

std::wstring NativePageModel::BuildMusicCommand(std::string_view action) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", action}}.dump());
}

std::wstring NativePageModel::BuildMusicSeekCommand(double positionSeconds) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", "seek"}, {"position", positionSeconds}}.dump());
}

std::wstring NativePageModel::BuildMusicVolumeCommand(double volume01) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", "setVolume"},
        {"value", std::clamp(volume01, 0.0, 1.0)}}.dump());
}

std::wstring NativePageModel::BuildMusicBoolCommand(std::string_view action, bool value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildMusicStringCommand(std::string_view action, std::string_view value) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", action}, {"value", value}}.dump());
}

std::wstring NativePageModel::BuildMusicPlayNowCommand(std::string_view id, std::size_t index) {
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music"}, {"action", "playNow"}, {"id", id}, {"index", index}}.dump());
}

std::wstring NativePageModel::BuildMusicTrackCommand(std::string_view action, std::string_view id, std::uint64_t session) {
    Json j{{"version", 1}, {"scope", "music"}, {"action", action}, {"id", id}};
    if (session > 0) j["session"] = session;
    return Utf8ToWide(j.dump());
}

std::wstring NativePageModel::BuildMusicPreferencesApplyCommand(std::uint64_t request,
    std::uint64_t revision, const music::MusicPreferences& preferences) {
    const Json payload{
        {"version", 1},
        {"scope", "music-preferences"},
        {"action", "apply"},
        {"request", std::max<std::uint64_t>(1, request)},
        {"revision", revision},
        {"preferences", music::EncodeMusicPreferences(preferences)},
    };
    return Utf8ToWide(payload.dump(-1, ' ', true));
}

std::wstring NativePageModel::BuildMusicOnlineCommand(std::uint64_t request, std::string_view provider,
    std::string_view action, std::wstring_view query, std::string_view id,
    bool flag, std::size_t offset, std::size_t limit) {
    Json j{{"version", 1}, {"scope", "music-online"}, {"request", request},
        {"provider", provider}, {"action", action}};
    if (action == "search") {
        j["query"] = WideToUtf8(query);
        j["offset"] = offset;
        j["limit"] = std::clamp<std::size_t>(limit, 1, 100);
    } else if (action == "home" || action == "playlists") {
        j["offset"] = offset;
        j["limit"] = std::clamp<std::size_t>(limit, 1, 100);
    } else if (action == "playlist") {
        j["id"] = id;
        j["collectionType"] = "playlist";
    } else if (action == "play" || action == "enqueue" || action == "insertNext") {
        j["id"] = id;
    } else if (action == "like") {
        j["id"] = id;
        j["value"] = flag;
    }
    return Utf8ToWide(j.dump());
}

std::wstring NativePageModel::BuildMusicProviderAccountCommand(std::uint64_t request,
    std::string_view provider, std::string_view action) {
    if (action == "snapshot") {
        return Utf8ToWide(Json{{"version", 1}, {"scope", "music-provider-account"}, {"action", "snapshot"}}.dump());
    }
    return Utf8ToWide(Json{{"version", 1}, {"scope", "music-provider-account"},
        {"request", request}, {"provider", provider}, {"action", action}}.dump());
}

std::wstring NativePageModel::BuildMusicLibraryCommand(std::string_view action,
    std::string_view id, std::size_t offset, std::size_t limit) {
    Json j{{"version", 1}, {"scope", "music-library"}, {"action", action}};
    if (action == "page") {
        j["offset"] = offset;
        j["limit"] = std::clamp<std::size_t>(limit, 1, 100);
    } else if (action == "play" || action == "enqueue" || action == "insertNext" || action == "remove") {
        j["id"] = id;
    }
    return Utf8ToWide(j.dump());
}

std::wstring NativePageModel::BuildDiagnosticReportCommand(std::string_view action, std::wstring_view note) {
    Json j{{"version", 1}, {"scope", "diagnostic-report"}, {"action", action}};
    if (!note.empty()) j["note"] = WideToUtf8(note);
    return Utf8ToWide(j.dump());
}

ui::WallpaperPageCommand NativePageModel::BuildWallpaperCommand(ui::WallpaperAction action,
    std::string_view id, std::uint64_t display, bool flag, int volume) {
    ui::WallpaperPageCommand cmd;
    cmd.action = action;
    cmd.id = std::string(id);
    cmd.display = display;
    cmd.flag = flag;
    cmd.volume = std::clamp(volume, 0, 100);
    return cmd;
}

}  // namespace lume::platform::windows::native_ui
