#pragma once

#include "core/music/melody_analysis.h"
#include "core/music/music_preferences.h"
#include "core/music/music_types.h"
#include "core/ui/wallpaper_page_protocol.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lume::platform::windows::native_ui {

enum class NavPage {
    Home,
    Wallpapers,
    Widgets,
    Music,
    Settings,
};

enum class WallpaperFilter {
    All,
    Video,
    Image,
    Local,
    Liked,
};

enum class MusicSubTab {
    Discover,
    Library,
    Playlists,
    Likes,
    Lyrics,
};

enum class SettingsSubTab {
    General,
    Account,
    Appearance,
    BalancedMode,
    Diagnostics,
    About,
};

struct AppSettingsState {
    std::uint64_t revision = 0;
    std::wstring language = L"zh-CN";
    std::wstring uiTheme = L"dark-violet";
    int interfaceScale = 75;
    bool balancedMode = false;
    bool autostart = false;
    bool updateReminders = true;
    std::wstring dataDirectory;
    std::wstring wallpaperDirectory;
    std::vector<std::wstring> gamePrograms;
    bool busy = false;
    std::wstring error;
    std::wstring updateStatus = L"idle";
    std::wstring updateVersion;
    int updateProgress = 0;
};

struct AccountState {
    std::uint64_t revision = 0;
    std::wstring status = L"signed-out";
    bool busy = false;
    std::wstring error;
    std::wstring id;
    std::wstring displayName;
    std::wstring avatarUrl;
    bool vip = false;
    std::wstring vipExpiresAt;
};

struct WallpaperItem {
    std::string id;
    std::wstring title;
    std::string kind = "image";
    std::wstring thumbnail;
    std::wstring heroThumbnail;
    std::wstring url;
    std::uint64_t bytes = 0;
    int width = 0;
    int height = 0;
    bool local = false;
    bool official = true;
    bool missing = false;
    bool liked = false;
    int homeOrder = 0;
};

struct WallpaperDisplayState {
    std::uint64_t id = 0;
    std::string idText;
    std::wstring name;
    int width = 0;
    int height = 0;
    bool primary = false;
    std::string wallpaperId;
    std::string state = "stopped";
    bool autoPaused = false;
    std::string fit = "cover";
    int volume = 0;
    std::wstring error;
};

struct WallpaperDownloadProgress {
    bool active = false;
    std::string id;
    int progress = 0;
    std::uint64_t bytesReceived = 0;
    std::uint64_t bytesTotal = 0;
};

struct WallpaperState {
    std::uint64_t revision = 0;
    std::string status = "idle";
    std::wstring error;
    std::string loadStatus;
    std::string catalogStatus;
    std::wstring catalogError;
    bool playerAvailable = true;
    bool pauseFullscreen = true;
    std::vector<WallpaperItem> catalog;
    std::vector<WallpaperItem> library;
    std::set<std::string> likedIds;
    std::vector<WallpaperDisplayState> displays;
    std::uint64_t selectedDisplayId = 0;
    WallpaperDownloadProgress download;
};

struct WidgetModuleState {
    std::string id;
    std::wstring titleZh;
    std::wstring titleEn;
    std::wstring descZh;
    std::wstring descEn;
    bool enabled = false;
    bool running = false;
    bool locked = false;
    std::string material = "liquid-glass";
    std::string materialStatus;
    std::string loadStatus;
    std::wstring error;
    int width = 0;
    int height = 0;
    std::string style;
    std::string color;
    int scale = 100;
};

struct MusicTrackItem {
    std::string id;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    std::wstring artwork;
    double duration = 0.0;
    bool vipRequired = false;
    std::wstring membershipBadge;
};

struct MusicCollectionItem {
    std::string id;
    std::string type = "playlist";
    std::wstring title;
    std::wstring artwork;
    int trackCount = 0;
};

struct MusicProviderAccount {
    std::string provider;
    std::uint64_t request = 0;
    std::string status = "signed-out";
    std::string phase;
    std::wstring userId;
    std::wstring displayName;
    std::wstring qrImage;
    std::wstring qrText;
    std::wstring error;
    std::wstring avatarUrl;
    std::wstring loginMode;
};

struct MusicLyricLine {
    double startTime = 0.0;
    double endTime = 0.0;
    std::wstring fullText;
    std::wstring translation;
    std::wstring romanization;
};

struct MusicState {
    std::uint64_t revision = 0;
    std::uint64_t session = 0;
    std::string status = "empty";
    bool playing = false;
    std::string repeat = "none";
    bool shuffle = false;
    double volume = 0.7;
    bool muted = false;
    double position = 0.0;
    double duration = 0.0;
    int currentIndex = -1;
    std::optional<MusicTrackItem> current;
    std::vector<MusicTrackItem> queue;
    std::wstring error;
    std::string requestedQuality = "standard";
    std::string quality = "standard";

    std::string activeProvider = "netease";
    std::string onlineStatus = "idle";
    std::string onlineAction;
    std::wstring onlineError;
    std::vector<MusicTrackItem> recommendations;
    std::vector<MusicCollectionItem> playlists;
    std::vector<MusicTrackItem> searchResults;
    std::vector<MusicTrackItem> likes;
    std::vector<MusicTrackItem> libraryTracks;
    std::size_t libraryTotal = 0;
    bool libraryLoaded = false;
    std::unordered_map<std::string, MusicProviderAccount> accounts;

    std::string lyricsTrackId;
    std::vector<MusicLyricLine> lyrics;
    music::AudioAnalysis analysis;
    std::uint64_t stateTickMs = 0;
    std::string melodyTrackId;
    music::MelodyAnalysis melody;
    music::MusicPreferences preferences;
    std::uint64_t preferencesRevision = 0;
};

struct DiagnosticsState {
    std::size_t eventCount = 0;
    std::size_t mismatchCount = 0;
    std::wstring reportStatus = L"idle";
    std::wstring reportSummary;
    std::wstring reportError;
};

class NativePageModel {
public:
    NativePageModel();

    bool ApplyMessage(std::wstring_view jsonMessage);

    bool IsDarkTheme() const noexcept { return appSettings.uiTheme != L"light-blue"; }
    std::wstring_view Tr(std::wstring_view zhCn, std::wstring_view en, std::wstring_view zhTw = {}) const noexcept;

    std::vector<WallpaperItem> MergedWallpapers() const;
    WidgetModuleState* FindWidget(std::string_view id) noexcept;
    const WidgetModuleState* FindWidget(std::string_view id) const noexcept;
    const MusicProviderAccount* ActiveProviderAccount() const noexcept;
    std::uint64_t NextRequestId() noexcept { return ++nextRequestId_; }

    NavPage activePage = NavPage::Home;
    WallpaperFilter wallpaperFilter = WallpaperFilter::All;
    MusicSubTab musicTab = MusicSubTab::Discover;
    SettingsSubTab settingsTab = SettingsSubTab::General;

    std::string selectedWidgetId = "clock";
    std::string selectedWallpaperId;
    std::wstring wallpaperSearch;
    std::wstring musicSearch;
    std::wstring accountNameDraft;

    AppSettingsState appSettings;
    AccountState account;
    WallpaperState wallpaper;
    std::vector<WidgetModuleState> widgets;
    MusicState music;
    DiagnosticsState diagnostics;
    std::wstring statusBanner;

    static std::wstring Utf8ToWide(std::string_view utf8);
    static std::string WideToUtf8(std::wstring_view wide);

    static std::wstring BuildAppSettingsCommand(std::string_view action);
    static std::wstring BuildAppSettingsBoolCommand(std::string_view action, bool value);
    static std::wstring BuildAppSettingsStringCommand(std::string_view action, std::string_view value);
    static std::wstring BuildAppSettingsIntCommand(std::string_view action, int value);
    static std::wstring BuildAppSettingsUintCommand(std::string_view action, unsigned value);
    static std::wstring BuildAccountCommand(std::string_view action, std::optional<std::wstring_view> value = {});
    static std::wstring BuildMusicCommand(std::string_view action);
    static std::wstring BuildMusicSeekCommand(double positionSeconds);
    static std::wstring BuildMusicVolumeCommand(double volume01);
    static std::wstring BuildMusicBoolCommand(std::string_view action, bool value);
    static std::wstring BuildMusicStringCommand(std::string_view action, std::string_view value);
    static std::wstring BuildMusicPlayNowCommand(std::string_view id, std::size_t index);
    static std::wstring BuildMusicTrackCommand(std::string_view action, std::string_view id, std::uint64_t session = 0);
    static std::wstring BuildMusicPreferencesApplyCommand(std::uint64_t request, std::uint64_t revision,
        const music::MusicPreferences& preferences);
    static std::wstring BuildMusicOnlineCommand(std::uint64_t request, std::string_view provider,
        std::string_view action, std::wstring_view query = {}, std::string_view id = {},
        bool flag = false, std::size_t offset = 0, std::size_t limit = 30);
    static std::wstring BuildMusicProviderAccountCommand(std::uint64_t request,
        std::string_view provider, std::string_view action);
    static std::wstring BuildMusicLibraryCommand(std::string_view action,
        std::string_view id = {}, std::size_t offset = 0, std::size_t limit = 50);
    static std::wstring BuildDiagnosticReportCommand(std::string_view action, std::wstring_view note = {});
    static ui::WallpaperPageCommand BuildWallpaperCommand(ui::WallpaperAction action,
        std::string_view id = {}, std::uint64_t display = 0, bool flag = false, int volume = 0);

private:
    std::uint64_t nextRequestId_ = 1;

    void InitDefaultWidgets();
    void ApplyNavigate(std::string_view page, std::string_view section);
    static bool ContainsCaseInsensitive(std::wstring_view haystack, std::wstring_view needle);
};

}  // namespace lume::platform::windows::native_ui
