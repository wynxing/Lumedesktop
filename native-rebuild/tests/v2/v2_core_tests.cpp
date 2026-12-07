#include "apps/shell/music_provider_account_session.h"
#include "core/music/music_host_protocol.h"
#include "core/music/music_model.h"
#include "core/settings/json_settings_codec.h"
#include "core/ui/account_page_protocol.h"
#include "core/ui/application_settings_page_protocol.h"
#include "core/ui/music_library_protocol.h"
#include "core/ui/music_page_protocol.h"
#include "core/ui/wallpaper_page_protocol.h"
#include "core/window/screen_fit.h"
#include "platform/windows/music_online_provider.h"
#include "platform/windows/music_provider_http.h"
#include "platform/windows/native_page_window.h"
#include "platform/windows/native_ui/native_page_model.h"
#include "platform/windows/native_ui/native_ui_controls.h"
#include "platform/windows/native_ui/qr_encode.h"
#include "core/music/music_online_lyrics.h"

#include "platform/windows/music_host_client.h"
#include "platform/windows/organizer/organizer_icon_client.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {
void Expect(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void TestSettingsCodec() {
    lume::settings::JsonSettingsCodec codec;
    lume::settings::SettingsSnapshot snapshot;
    snapshot.clock.enabled = true;
    std::string text;
    Expect(codec.Encode(snapshot, text), "a current settings snapshot encodes");
    lume::settings::SettingsSnapshot decoded;
    Expect(codec.Decode(text, decoded), "encoded settings decode");
    Expect(decoded.schemaVersion == lume::settings::kCurrentSchemaVersion, "schema version round-trips");
    Expect(decoded.clock.enabled, "clock enabled round-trips");
    Expect(decoded.clock.style == snapshot.clock.style, "clock style round-trips");
    Expect(decoded.widgets.empty(), "the codec keeps the widget list empty");
    snapshot.schemaVersion = 0;
    Expect(!codec.Encode(snapshot, text), "an unknown schema version is rejected");
    Expect(!codec.Decode("{}", decoded), "settings json without a clock is rejected");
}

void TestScreenFit() {
    Expect(lume::window::FitScale(2048, 1152) == 1.0, "the reference display keeps the tuned defaults");
    Expect(lume::window::FitScale(2560, 1440) == 1.0, "larger displays never enlarge defaults");
    Expect(lume::window::FitScale(1280, 720) == lume::window::FitMinimum, "small displays stop at the floor");
    Expect(lume::window::FitScale(0, 720) == 1.0 && lume::window::FitScale(1280, -1) == 1.0,
           "invalid monitor sizes leave defaults unchanged");
    Expect(lume::window::FitLength(820, 0.7, 320) == 574, "fitted length shrinks by the scale");
    Expect(lume::window::FitLength(420, 0.7, 320) == 320, "fitted length respects the minimum");
    const lume::window::PhysicalRect work{0, 0, 1000, 600};
    const auto first = lume::window::FreeSlot(work, 300, 150, 30, 10, {});
    Expect(first.x == 670 && first.y == 30, "the first free slot is the top-right");
}

void TestMusicModel() {
    lume::music::MusicModel model;
    Expect(!model.Play(), "an empty queue cannot start");
    Expect(!model.Next(), "an empty queue cannot advance");
    lume::music::Track track;
    track.id = "one";
    track.title = "One";
    track.duration = 180;
    model.ReplaceQueue({track});
    Expect(model.PlayNow(0), "the first track can start");
    Expect(model.Snapshot().playing, "play now enters the playing state");
    Expect(model.Snapshot().current.has_value() && model.Snapshot().current->id == "one",
           "play now selects the requested track");
    Expect(model.Seek(190), "seek accepts a finite position");
    Expect(model.Snapshot().position == 180, "seek clamps to the track duration");
    Expect(model.Pause(), "pause accepts the current track");
    Expect(!model.Snapshot().playing, "pause clears the playing flag");
    Expect(model.Snapshot().current.has_value() && model.Snapshot().current->id == "one",
           "pause keeps the current track");
}

void TestMusicProtocol() {
    Expect(lume::music::ValidAudioQuality("lossless"), "lossless is a known quality");
    Expect(!lume::music::ValidAudioQuality("tape"), "an unknown quality is rejected");
    lume::music::HostCommand command;
    command.session = "v2";
    command.sequence = 7;
    command.action = "pause";
    const std::string text = lume::music::EncodeHostCommand(command);
    const auto decoded = lume::music::DecodeHostCommand(text);
    Expect(decoded.has_value(), "a pause command decodes");
    Expect(decoded->session == "v2" && decoded->sequence == 7 && decoded->action == "pause",
           "command fields round-trip");
    Expect(!lume::music::DecodeHostCommand("{\"action\":\"nope\"}").has_value(),
           "a command without the required fields is rejected");
}

void TestNativeMusicProviders() {
    using namespace lume::music::auth;
    const auto guard = CreateQishuiGuard();
    Expect(guard.guardKey.find("-----BEGIN PRIVATE KEY-----") != std::string::npos && !guard.csr.empty(),
           "CNG generates Qishui ECDSA P-256 key and PKCS#10 CSR");
    const auto sig = SignQishuiTicketGuard(guard.guardKey, "ticket=t&path=/api/luna/v1/platform/me/info/&timestamp=1");
    Expect(sig.size() > 8 && static_cast<unsigned char>(sig[0]) == 0x30,
           "CNG signs ticket-guard request in ASN.1 DER format");

    Json secrets = Json::object();
    const std::string qrB64 = Base64("png");
    int polls = 0;
    auto authTransport = [&](const HttpRequest& r, const Cancelled&) -> HttpResponse {
        Expect(ValidHttpRequest(r), "Qishui auth route passes fixed policy");
        if (r.url.find("/oauth/get_qrcode/") != std::string::npos)
            return {200, Json{{"data", {{"token", "t1"}, {"qrcode", qrB64}}}}.dump(), "application/json", {}, {}};
        if (r.url.find("/oauth/check_qrcode/") != std::string::npos) {
            if (++polls == 1) return {200, Json{{"data", {{"status", "scanned"}}}}.dump(), "application/json", {}, {}};
            return {200, Json{{"data", {{"status", "confirmed"}, {"code", "c1"}}}}.dump(), "application/json", {}, {}};
        }
        if (r.url.find("/access/code/get/") != std::string::npos)
            return {200, Json{{"err_no", 0}, {"data", {{"access_code", "ac1"}, {"open_id", "oid1"}, {"expires_time", 7200}}}}.dump(), "application/json", {}, {}};
        if (r.url.find("/passport/open/get_access_ticket/") != std::string::npos) {
            const std::string srv = Base64(Json{{"ticket", "tk1"}, {"ts_sign", "ts1"}, {"client_cert", "cert1"}}.dump());
            return {200, Json{{"err_no", 0}}.dump(), "application/json", {}, {}, {{"bd-ticket-guard-server-data", srv}}};
        }
        return {200, Json{{"err_no", 0}, {"data", {{"my_info", {{"id", "77"}, {"nickname", "V2Qishui"}, {"is_vip", true}}}}}}.dump(), "application/json", {}, {}};
    };
    const auto beginReply = RunQishui(Operation::Begin, secrets, {}, authTransport);
    Expect(beginReply.status == "authorizing" && beginReply.phase == "waiting" &&
           beginReply.qrImage == "data:image/png;base64," + qrB64, "Qishui native QR begin works");
    Expect(RunQishui(Operation::Poll, secrets, {}, authTransport).phase == "scanned", "Qishui native poll scanned");
    const auto signedReply = RunQishui(Operation::Poll, secrets, {}, authTransport);
    Expect(signedReply.status == "signed-in" && signedReply.userId == "77" && signedReply.displayName == "V2Qishui",
           "Qishui native poll completes ticket-guard sign-in");

    auto onlineTransport = [&](const HttpRequest& r, const Cancelled&) -> HttpResponse {
        Expect(ValidHttpRequest(r), "Qishui online route passes fixed policy");
        if (r.url.find("/client/token/get/") != std::string::npos)
            return {200, Json{{"err_no", 0}, {"client_token", "guest-tok"}}.dump(), "application/json", {}, {}};
        if (r.url.find("/search/") != std::string::npos) {
            return {200, Json{{"err_no", 0}, {"data", {{"result_groups", Json::array({
                {{"id", "tracks"}, {"has_more", false}, {"next_cursor", 1}, {"data", Json::array({
                    {{"entity", {{"track", {{"base_info", {{"id", "999"}, {"name", "QishuiSong"}, {"duration_ms", 120000}}},
                        {"related_info", {{"artist_links", Json::array({{{"id", "1"}, {"name", "QArtist"}}})}, {"album_link", {{"id", "2"}, {"name", "QAlbum"}}}}},
                        {"display_info", {{"cover_url", {{"urls", Json::array({"https://p3.douyinpic.com/c.jpg"})}}}}}}}}}}
                })}}
            })}}}}.dump(), "application/json", {}, {}};
        }
        return {200, Json{{"err_no", 0}, {"data", {{"media_list", Json::array({{
            {"media_id", "999"},
            {"track_entity", {
                {"base_info", {{"id", "999"}, {"name", "QishuiSong"}, {"duration_ms", 120000}}},
                {"display_info", {{"lyric_info", {{"lyric_entity", {{"type", "lrc"}, {"content", "[00:01.00]Native Qishui"}}}}}}},
                {"player_info", {{"full", {{"video_model_info", {{"video_model", Json{{"video_list", Json::array({
                    {{"main_url", "https://v3.douyinvod.com/play.m4a"}, {"video_meta", {{"quality", "lossless"}, {"bitrate", 900000}}}}
                })}}.dump()}}}}}}}
            }}
        }})}}}}.dump(), "application/json", {}, {}};
    };
    const auto searchRes = lume::music::online::Execute(Provider::Qishui, "search",
        {{"query", "test"}, {"limit", 5}}, Json::object(), {}, onlineTransport);
    Expect(searchRes.at("tracks").size() == 1 && searchRes.at("tracks")[0]["id"] == "qishui:999",
           "Qishui guest search runs natively");
    const auto audioRes = lume::music::online::Execute(Provider::Qishui, "resolve",
        {{"id", "999"}, {"quality", "lossless"}}, Json::object(), {}, onlineTransport);
    Expect(audioRes.at("url") == "https://v3.douyinvod.com/play.m4a" && audioRes.at("quality") == "lossless",
           "Qishui audio resolve runs natively");
    const auto rawLyrics = lume::music::online::Execute(Provider::Qishui, "lyrics",
        {{"id", "999"}}, Json::object(), {}, onlineTransport);
    const auto parsedLyrics = lume::music::ParseOnlineLyrics(Provider::Qishui, rawLyrics, 120.0);
    Expect(parsedLyrics.error.empty() && parsedLyrics.lines.size() == 1 &&
           parsedLyrics.lines[0].fullText == "Native Qishui", "Qishui lyrics resolve and parse natively");

    lume::shell::MusicProviderAccountOptions options;
    options.load = [](Provider) { return Json::object(); };
    options.save = [](Provider, const Json&) {};
    options.clear = [](Provider) {};
    options.execute = [&](Provider, Operation o, Json& s, const Cancelled& c) {
        return RunQishui(o, s, c, authTransport);
    };
    lume::shell::MusicProviderAccountSession session(options);
    session.HandlePage({"begin", Provider::Qishui, 1});
    bool reachedAuthorizing = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto text = session.State();
        const auto state = Json::parse(text.begin(), text.end());
        const auto& qishui = state.at("accounts").at(3);
        if (qishui.at("status") == "authorizing") {
            reachedAuthorizing = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    Expect(reachedAuthorizing, "account session completes qishui begin natively");
    session.Shutdown();
}
void TestInProcessMusicHost() {
    lume::music::MusicHostClient client({});
    Expect(!client.Running(), "a new host client is stopped");
    std::string latest;
    Expect(client.Start([&](std::string event) { latest = std::move(event); }),
           "the host starts inside this process");
    Expect(client.Running(), "start marks the host running");
    Expect(!client.Send("not-a-command"), "an invalid frame is rejected");
    Expect(client.Running(), "an invalid frame does not stop the host");
    lume::music::HostCommand command;
    command.session = "v2";
    command.sequence = 1;
    command.action = "hello";
    Expect(client.Send(lume::music::EncodeHostCommand(command)), "hello is accepted");
    Expect(latest.find("\"status\":\"empty\"") != std::string::npos, "hello reports an empty engine");
    command.sequence = 2;
    command.action = "load";
    command.source = "C:\\bad\"track.wav";
    Expect(client.Send(lume::music::EncodeHostCommand(command)), "load of a rejected source returns an event");
    Expect(latest.find("load-failed") != std::string::npos, "a rejected source fails without a sound device");
    command.sequence = 3;
    command.action = "play";
    command.source.clear();
    Expect(client.Send(lume::music::EncodeHostCommand(command)), "play without a track returns an event");
    Expect(latest.find("not-loaded") != std::string::npos, "play stays not-loaded");
    client.Stop();
    Expect(!client.Running(), "stop clears the in-process host");
    client.Stop();
    Expect(!client.Send(lume::music::EncodeHostCommand(command)), "send after stop fails");
}

std::atomic_bool g_iconDelayRelease{false};
std::atomic_bool g_iconDelayEntered{false};
std::atomic_bool g_iconDelayLeft{false};

void HangOrganizerIconExtract() {
    g_iconDelayEntered.store(true);
    while (!g_iconDelayRelease.load()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    g_iconDelayLeft.store(true);
}

bool WaitFlag(const std::atomic_bool& flag, int milliseconds) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (!flag.load()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

void VerifyStuckIconExtract(bool stopRequested) {
    g_iconDelayRelease.store(false);
    g_iconDelayEntered.store(false);
    g_iconDelayLeft.store(false);
    lume::platform::windows::SetOrganizerIconExtractDelayForTest(HangOrganizerIconExtract);
    struct Reset {
        ~Reset() {
            g_iconDelayRelease.store(true);
            lume::platform::windows::SetOrganizerIconExtractDelayForTest(nullptr);
        }
    } reset;
    lume::platform::windows::OrganizerIconExtractor extractor(L"", 400);
    std::atomic_bool cancelled{false};
    std::atomic_bool finished{false};
    std::shared_ptr<const lume::platform::windows::WidgetBitmap> icon;
    const auto started = std::chrono::steady_clock::now();
    std::thread reader([&] {
        icon = extractor.Read(L"C:\\lume-stuck-icon-test.exe", cancelled);
        finished.store(true);
    });
    Expect(WaitFlag(g_iconDelayEntered, 2000), "stuck icon extract reaches the worker");
    if (stopRequested) {
        const auto stopStarted = std::chrono::steady_clock::now();
        Expect(extractor.Stop(), "stop returns while icon extract is stuck");
        const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - stopStarted).count();
        Expect(stopMs < 500, "stop does not join a stuck icon extract");
    }
    Expect(WaitFlag(finished, 2000), "stuck icon extract returns without waiting for the worker");
    reader.join();
    Expect(!icon, "a timed out or stopped icon extract returns nothing");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    Expect(elapsed < 2000, "stuck icon extract does not hang the caller");
    if (!stopRequested) Expect(elapsed >= 300, "icon extract waits until its timeout");
    g_iconDelayRelease.store(true);
    Expect(WaitFlag(g_iconDelayLeft, 2000), "stuck icon worker leaves the test hook");
}

void VerifyBoundedIconWorkers() {
    g_iconDelayRelease.store(false);
    g_iconDelayEntered.store(false);
    g_iconDelayLeft.store(false);
    lume::platform::windows::SetOrganizerIconExtractDelayForTest(HangOrganizerIconExtract);
    struct Reset {
        ~Reset() {
            g_iconDelayRelease.store(true);
            lume::platform::windows::SetOrganizerIconExtractDelayForTest(nullptr);
        }
    } reset;
    lume::platform::windows::OrganizerIconExtractor extractor(L"", 400);
    std::atomic_bool cancelled{false};
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 6; ++i) {
        const auto icon = extractor.Read(L"C:\\lume-stuck-icon-test.exe", cancelled);
        Expect(!icon, "a blocked icon read returns nothing");
    }
    Expect(g_iconDelayEntered.load(), "blocked icon reads reach the one worker");
    Expect(extractor.WorkerThreadsStarted() == 1, "stuck icon reads share one worker");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    Expect(elapsed >= 1800, "blocked icon reads keep waiting on the one worker");
    g_iconDelayRelease.store(true);
    Expect(WaitFlag(g_iconDelayLeft, 2000), "bounded icon worker leaves the test hook");
    Expect(extractor.Stop(), "stop joins the idle icon worker");
}

void TestStuckIconExtract() {
    VerifyStuckIconExtract(false);
    VerifyStuckIconExtract(true);
    VerifyBoundedIconWorkers();
}

void TestNativePageUi() {
    using namespace lume::platform::windows::native_ui;

    const auto emptyRange = ComputeVirtualGridRange(0, 4, 190.f, 14.f, 0.f, 500.f);
    Expect(emptyRange.firstIndex == 0 && emptyRange.endIndex == 0 && emptyRange.totalHeight == 0.f,
           "empty virtual grid produces zero range");

    const auto range = ComputeVirtualGridRange(100, 4, 190.f, 14.f, 408.f, 420.f, 1);
    Expect(range.firstIndex == 4 && range.endIndex <= 28 && range.totalHeight > 4000.f,
           "virtual grid culls rows outside scrolled viewport");

    const auto darkPal = MakeThemePalette(true);
    const auto lightPal = MakeThemePalette(false);
    Expect(darkPal.dark && !lightPal.dark && darkPal.backdropTint.r < lightPal.backdropTint.r,
           "theme palette contrasts dark and light Mica tints");

    UiInteractionState ui;
    bool clicked = false;
    float slidValue = -1.f;
    std::vector<UiControl> ctrls;
    UiControl btn{"btn.1", ControlKind::Button, {10.f, 10.f, 100.f, 30.f}, L"Go"};
    btn.onClick = [&] { clicked = true; };
    ctrls.push_back(std::move(btn));

    UiControl sld{"sld.1", ControlKind::Slider, {10.f, 60.f, 200.f, 20.f}};
    sld.minVal = 50.f;
    sld.maxVal = 75.f;
    sld.onSlide = [&](float v) { slidValue = v; };
    ctrls.push_back(std::move(sld));

    Expect(ui.OnMouseMove(ctrls, 20.f, 20.f) && ui.hoverId == "btn.1", "hover tracks button");
    Expect(ui.OnMouseDown(ctrls, 20.f, 20.f) && ui.OnMouseUp(ctrls, 20.f, 20.f) && clicked,
           "button fires onClick inside hit bounds");
    Expect(ui.OnMouseDown(ctrls, 110.f, 70.f) && std::abs(slidValue - 62.5f) < 0.1f,
           "slider maps midpoint to 62.5");
    ui.OnMouseUp(ctrls, 110.f, 70.f);

    NativePageModel model;
    Expect(model.ApplyMessage(LR"({"version":1,"type":"app-settings-state","language":"en","uiTheme":"light-blue","interfaceScale":65,"balancedMode":true})"),
           "app-settings-state updates model");
    Expect(!model.IsDarkTheme() && model.appSettings.interfaceScale == 65 && model.Tr(L"中文", L"English") == L"English",
           "model reflects light theme, scale, and localization");

    Expect(model.ApplyMessage(LR"({"version":1,"type":"wallpaper-state","catalog":[{"id":"w1","title":"Cyber City","kind":"video"},{"id":"w2","title":"Ocean","kind":"image"}],"library":[{"id":"w1","title":"Cyber City","kind":"video"}],"likedIds":["w2"],"displays":[{"id":"1","name":"Main","primary":true,"state":"playing"}]})"),
           "wallpaper-state merges library and catalog");
    Expect(model.MergedWallpapers().size() == 2, "merged catalog deduplicates library item");
    model.wallpaperFilter = WallpaperFilter::Liked;
    Expect(model.MergedWallpapers().size() == 1 && model.MergedWallpapers()[0].id == "w2",
           "liked filter selects w2");
    model.wallpaperFilter = WallpaperFilter::All;
    model.wallpaperSearch = L"cyber";
    Expect(model.MergedWallpapers().size() == 1 && model.MergedWallpapers()[0].id == "w1",
           "case-insensitive wallpaper search narrows results");

    Expect(model.ApplyMessage(LR"({"version":1,"type":"navigate","page":"clock"})"), "navigate jumps to clock widget");
    Expect(model.activePage == NavPage::Widgets && model.selectedWidgetId == "clock", "navigate updates active widget");
    Expect(model.ApplyMessage(LR"({"version":1,"type":"clock-state","enabled":true,"running":true,"locked":false})"),
           "clock-state updates widget status");
    Expect(model.FindWidget("clock") && model.FindWidget("clock")->enabled && model.FindWidget("clock")->running,
           "clock widget state matches message");

    Expect(lume::ui::ParseApplicationSettingsPageJson(NativePageModel::BuildAppSettingsStringCommand("uiTheme", "dark-violet")).has_value(),
           "app-settings command round-trips parser");
    Expect(lume::ui::ParseAccountPageJson(NativePageModel::BuildAccountCommand("updateName", L"Alice")).has_value(),
           "account command round-trips parser");
    Expect(lume::ui::ParseMusicPageJson(NativePageModel::BuildMusicCommand("toggle")).has_value(),
           "music toggle command round-trips parser");
    Expect(lume::ui::ParseMusicLibraryCommand(NativePageModel::BuildMusicLibraryCommand("snapshot")).has_value(),
           "music-library command round-trips parser");
    Expect(lume::ui::ParseWallpaperPageJson(L"{\"version\":1,\"scope\":\"wallpaper\",\"action\":\"refresh\"}").has_value(),
           "wallpaper command parser healthy");

    const auto qrHello = EncodeQrMatrix("hello");
    Expect(qrHello.has_value() && qrHello->size == 21, "hello encodes as Version 1 (21x21) QR");
    // "hello" selects mask 7. Row 8 is the horizontal format strip, MSB at column 0,
    // with the timing module at column 6: #..#.##.#
    Expect(qrHello->At(8, 0) && !qrHello->At(8, 1) && !qrHello->At(8, 2) && qrHello->At(8, 3) &&
               !qrHello->At(8, 4) && qrHello->At(8, 5) && qrHello->At(8, 6) && !qrHello->At(8, 7) && qrHello->At(8, 8),
           "QR format bar MSB-to-LSB ordering matches ISO/IEC 18004 (hello mask 7)");
    // Exact ISO/IEC 18004 dark module + bottom-left format bit 14 at (size-1, 8)
    Expect(qrHello->At(qrHello->size - 8, 8) && qrHello->At(qrHello->size - 1, 8),
           "QR dark module and bottom-left format strip match spec");

    const auto qrNetease = EncodeQrMatrix("https://music.163.com/login?codekey=01234567-89ab-cdef-0123-456789abcdef");
    Expect(qrNetease.has_value() && qrNetease->size >= 29 && qrNetease->At(0, 0) && qrNetease->At(3, 3) &&
               !qrNetease->At(1, 1) && qrNetease->At(0, qrNetease->size - 1) &&
               qrNetease->At(qrNetease->size - 8, 8),
           "QR encoder generates valid V5 matrix for NetEase URLs");
    const auto qrKugou = EncodeQrMatrix("https://h5.kugou.com/apps/loginQRCode/html/index.html?qrcode=abc1234567890xyz");
    Expect(qrKugou.has_value() && qrKugou->size >= 33 && !EncodeQrMatrix("").has_value(),
           "QR encoder handles Kugou URLs and rejects empty input");

    // The music-host test leaves this thread in the MTA. A UI window needs its
    // own STA, so the verification run happens on a fresh thread.
    int winResult = 1;
    bool gotReady = false;
    const auto started = std::chrono::steady_clock::now();
    std::thread windowThread([&] {
        lume::platform::windows::NativePageWindow pageWindow;
        winResult = pageWindow.Run(GetModuleHandleW(nullptr),
            [&](lume::ui::PageCommand cmd) -> std::wstring {
                if (cmd == lume::ui::PageCommand::Ready) {
                    gotReady = true;
                    return LR"({"version":1,"type":"app-settings-state","uiTheme":"light-blue"})";
                }
                return {};
            }, true);
    });
    windowThread.join();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    Expect(winResult == 0 && gotReady && elapsedMs < 2000,
           "NativePageWindow verification run emits Ready, paints first frame, and closes");
}
}  // namespace

int RunMarkdownOpenccTests();

int main() {
    TestSettingsCodec();
    TestScreenFit();
    TestMusicModel();
    TestMusicProtocol();
    TestNativeMusicProviders();
    TestInProcessMusicHost();
    TestStuckIconExtract();
    TestNativePageUi();
    if (RunMarkdownOpenccTests() != 0) return 1;
    std::cout << "lume-v2-tests passed\n";
    return 0;
}
