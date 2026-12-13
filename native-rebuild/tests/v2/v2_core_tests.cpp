#include "apps/shell/almanac_session.h"
#include "apps/shell/music_provider_account_session.h"
#include "apps/shell/performance_session.h"
#include "apps/shell/widget_instances.h"
#include "core/widget/widget_bundle_store.h"
#include "core/widget/widget_descriptor.h"
#include "core/widget/widget_preferences_store.h"
#include "platform/windows/local_settings_file_store.h"
#include "core/taskbar/taskbar_controller.h"
#include "platform/windows/taskbar/taskbar_runtime.h"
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
#include "platform/windows/notes/notes_page_window.h"
#include "platform/windows/native_ui/native_page_model.h"
#include "platform/windows/native_ui/native_ui_controls.h"
#include "platform/windows/native_ui/qr_encode.h"
#include "core/music/music_online_lyrics.h"

#include "platform/windows/music_host_client.h"
#include "platform/windows/organizer/organizer_icon_client.h"
#include "platform/windows/material/material_api.h"
#include "platform/windows/material/desktop-window.h"
#include "platform/windows/material/widget_material_runtime.h"
#include "platform/windows/mpv_process_controller.h"

#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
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

std::string DecodeQrBytePayload(const lume::platform::windows::native_ui::QrMatrix& qr) {
    const int size = qr.size;
    if (size < 21 || ((size - 17) % 4) != 0) return {};
    const int version = (size - 17) / 4;

    std::uint32_t fmt1 = 0;
    for (int i = 0; i <= 5; ++i) fmt1 = (fmt1 << 1) | (qr.At(8, i) ? 1u : 0u);
    fmt1 = (fmt1 << 1) | (qr.At(8, 7) ? 1u : 0u);
    fmt1 = (fmt1 << 1) | (qr.At(8, 8) ? 1u : 0u);
    fmt1 = (fmt1 << 1) | (qr.At(7, 8) ? 1u : 0u);
    for (int i = 9; i < 15; ++i) fmt1 = (fmt1 << 1) | (qr.At(14 - i, 8) ? 1u : 0u);

    std::uint32_t fmt2 = 0;
    for (int i = 0; i < 7; ++i) fmt2 = (fmt2 << 1) | (qr.At(size - 1 - i, 8) ? 1u : 0u);
    for (int i = 7; i < 15; ++i) fmt2 = (fmt2 << 1) | (qr.At(8, size - 15 + i) ? 1u : 0u);
    if (fmt1 != fmt2) return {};

    const std::uint32_t rawFmt = fmt1 ^ 0x5412u;
    const std::uint32_t fmtData = (rawFmt >> 10) & 31u;
    if ((fmtData >> 3) != 0u) return {};  // EC level M == 00
    int bch = static_cast<int>(fmtData);
    for (int i = 0; i < 10; ++i) bch = (bch << 1) ^ ((bch >> 9) * 0x537);
    const std::uint32_t expectFmt = (fmtData << 10) | static_cast<std::uint32_t>(bch);
    if (rawFmt != expectFmt) return {};
    const int mask = static_cast<int>(fmtData & 7u);

    std::vector<bool> isFunc(static_cast<std::size_t>(size) * static_cast<std::size_t>(size), false);
    const auto mark = [&](int r, int c) {
        if (r >= 0 && c >= 0 && r < size && c < size) {
            isFunc[static_cast<std::size_t>(r) * static_cast<std::size_t>(size) + static_cast<std::size_t>(c)] = true;
        }
    };
    for (int r = 0; r < 9; ++r) for (int c = 0; c < 9; ++c) mark(r, c);
    for (int r = 0; r < 9; ++r) for (int c = size - 8; c < size; ++c) mark(r, c);
    for (int r = size - 8; r < size; ++r) for (int c = 0; c < 9; ++c) mark(r, c);
    for (int i = 0; i < size; ++i) { mark(6, i); mark(i, 6); }
    if (version >= 7) {
        for (int i = 0; i < 18; ++i) {
            mark(size - 11 + i % 3, i / 3);
            mark(i / 3, size - 11 + i % 3);
        }
    }
    if (version >= 2) {
        const int numAlign = version / 7 + 2;
        const int step = ((size - 13) / (numAlign - 1) + 1) & ~1;
        std::vector<int> pos{6};
        for (int p = size - 7; static_cast<int>(pos.size()) < numAlign; p -= step) pos.push_back(p);
        std::reverse(pos.begin() + 1, pos.end());
        for (std::size_t i = 0; i < pos.size(); ++i) {
            for (std::size_t j = 0; j < pos.size(); ++j) {
                if ((i == 0 && j == 0) || (i == 0 && j == pos.size() - 1) || (i == pos.size() - 1 && j == 0)) continue;
                for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) mark(pos[i] + dy, pos[j] + dx);
            }
        }
    }

    std::vector<int> bits;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int col = right - j;
                const int row = (((right + 1) & 2) == 0) ? (size - 1 - vert) : vert;
                if (!isFunc[static_cast<std::size_t>(row) * static_cast<std::size_t>(size) + static_cast<std::size_t>(col)]) {
                    bool maskFlip = false;
                    switch (mask) {
                    case 0: maskFlip = ((row + col) % 2) == 0; break;
                    case 1: maskFlip = (row % 2) == 0; break;
                    case 2: maskFlip = (col % 3) == 0; break;
                    case 3: maskFlip = ((row + col) % 3) == 0; break;
                    case 4: maskFlip = ((row / 2 + col / 3) % 2) == 0; break;
                    case 5: maskFlip = ((row * col) % 2 + (row * col) % 3) == 0; break;
                    case 6: maskFlip = (((row * col) % 2 + (row * col) % 3) % 2) == 0; break;
                    case 7: maskFlip = (((row + col) % 2 + (row * col) % 3) % 2) == 0; break;
                    }
                    bits.push_back((qr.At(row, col) ? 1 : 0) ^ (maskFlip ? 1 : 0));
                }
            }
        }
    }
    struct BlockSpec {
        int version;
        int totalCodewords;
        int g1Blocks;
        int g1Data;
        int g2Blocks;
        int g2Data;
    };
    static constexpr BlockSpec kSpecs[] = {
        {1, 26, 1, 16, 0, 0},
        {2, 44, 1, 28, 0, 0},
        {3, 70, 1, 44, 0, 0},
        {4, 100, 2, 32, 0, 0},
        {5, 134, 2, 43, 0, 0},
        {6, 172, 4, 27, 0, 0},
        {7, 196, 4, 31, 0, 0},
        {8, 242, 2, 38, 2, 39},
        {9, 292, 3, 36, 2, 37},
        {10, 346, 4, 43, 1, 44},
        {11, 404, 1, 50, 4, 51},
        {12, 466, 6, 36, 2, 37},
    };
    const BlockSpec* spec = nullptr;
    for (const auto& candidate : kSpecs) {
        if (candidate.version == version) spec = &candidate;
    }
    if (!spec || static_cast<int>(bits.size()) < spec->totalCodewords * 8) return {};

    std::vector<std::uint8_t> codewords(static_cast<std::size_t>(spec->totalCodewords));
    for (int i = 0; i < spec->totalCodewords; ++i) {
        int value = 0;
        for (int k = 0; k < 8; ++k) value = (value << 1) | bits[static_cast<std::size_t>(i * 8 + k)];
        codewords[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value);
    }
    const int numBlocks = spec->g1Blocks + spec->g2Blocks;
    const int maxDataLen = std::max(spec->g1Data, spec->g2Data);
    std::vector<std::vector<std::uint8_t>> blocks(static_cast<std::size_t>(numBlocks));
    int codewordIndex = 0;
    for (int i = 0; i < maxDataLen; ++i) {
        for (int b = 0; b < numBlocks; ++b) {
            const int dataLen = b < spec->g1Blocks ? spec->g1Data : spec->g2Data;
            if (i < dataLen) {
                blocks[static_cast<std::size_t>(b)].push_back(codewords[static_cast<std::size_t>(codewordIndex++)]);
            }
        }
    }
    std::vector<int> dataBits;
    const int dataCodewords = spec->g1Blocks * spec->g1Data + spec->g2Blocks * spec->g2Data;
    dataBits.reserve(static_cast<std::size_t>(dataCodewords) * 8u);
    for (const auto& block : blocks) {
        for (std::uint8_t byte : block) {
            for (int k = 7; k >= 0; --k) dataBits.push_back((byte >> k) & 1);
        }
    }
    const auto readBits = [&](std::size_t& cursor, int count) -> int {
        if (cursor + static_cast<std::size_t>(count) > dataBits.size()) return -1;
        int val = 0;
        for (int i = 0; i < count; ++i) val = (val << 1) | dataBits[cursor++];
        return val;
    };
    std::size_t cursor = 0;
    if (readBits(cursor, 4) != 4) return {};
    const int lenBits = version >= 10 ? 16 : 8;
    const int byteLen = readBits(cursor, lenBits);
    if (byteLen <= 0 || byteLen > dataCodewords) return {};
    std::string decoded;
    decoded.reserve(static_cast<std::size_t>(byteLen));
    for (int i = 0; i < byteLen; ++i) {
        const int b = readBits(cursor, 8);
        if (b < 0) return {};
        decoded.push_back(static_cast<char>(b));
    }
    return decoded;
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
    Expect(qrHello.has_value() && qrHello->size == 21 && DecodeQrBytePayload(*qrHello) == "hello",
           "hello encodes as Version 1 (21x21) QR and decodes back cleanly");

    const std::string neteaseUrl = "https://music.163.com/login?codekey=01234567-89ab-cdef-0123-456789abcdef";
    const auto qrNetease = EncodeQrMatrix(neteaseUrl);
    Expect(qrNetease.has_value() && qrNetease->size >= 29 && DecodeQrBytePayload(*qrNetease) == neteaseUrl,
           "QR encoder generates decodable matrix for NetEase URLs");

    const std::string kugouUrl = "https://h5.kugou.com/apps/loginQRCode/html/index.html?qrcode=abc1234567890xyz";
    const auto qrKugou = EncodeQrMatrix(kugouUrl);
    Expect(qrKugou.has_value() && qrKugou->size >= 33 && DecodeQrBytePayload(*qrKugou) == kugouUrl &&
               !EncodeQrMatrix("").has_value(),
           "QR encoder handles Kugou URLs (decode round-trip) and rejects empty input");

    const std::string longUrl = "https://example.com/" + std::string(95, 'x');
    const auto qrV7 = EncodeQrMatrix(longUrl);
    Expect(qrV7.has_value() && qrV7->size == 45 && DecodeQrBytePayload(*qrV7) == longUrl,
           "QR encoder handles V7 (45x45) with version bits and decodes back cleanly");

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

void TestNativeNotesWindow() {
    bool gotSnapshot = false;
    bool openOk = false;
    bool closedCalled = false;
    std::thread notesThread([&] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        lume::platform::windows::NotesPageWindow win;
        lume::platform::windows::NotesPageOptions opts;
        opts.noteId = "n-test";
        opts.preferences.enabled = true;
        opts.preferences.width = 280;
        opts.preferences.height = 260;
        opts.preferences.x = 40;
        opts.preferences.y = 40;
        openOk = win.Open(GetModuleHandleW(nullptr),
            [&](const std::wstring& msg) {
                if (msg.find(L"\"snapshot\"") != std::wstring::npos) {
                    gotSnapshot = true;
                    win.Post(LR"({"version":1,"type":"notes-state","enabled":true,"running":true,"windowOpen":true,"locked":false,"material":"frosted-glass","loadStatus":"fresh","error":"","pinnedId":"n-test","desktopIds":["n-test"],"notes":[{"id":"n-test","title":"Hello","preview":"- [x] Done","createdAt":1,"updatedAt":2,"chars":8,"bytes":18}],"result":"snapshot","savedId":"","saved":false})");
                    win.Post(LR"({"version":1,"type":"notes-note","id":"n-test","title":"Hello","body":"# Note\n- [x] Done\n- [ ] Todo","createdAt":1,"updatedAt":2})");
                    win.RequestClose();
                }
            },
            [&] { closedCalled = true; }, std::move(opts));
        if (openOk) {
            MSG msg{};
            const ULONGLONG deadline = GetTickCount64() + 1500;
            while (win.IsOpen() && GetTickCount64() < deadline) {
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                Sleep(5);
            }
            win.Close();
        }
        CoUninitialize();
    });
    notesThread.join();
    Expect(openOk && gotSnapshot && closedCalled,
           "NotesPageWindow opens natively without WebView2, emits snapshot, renders markdown, and closes cleanly");

    // Verify manager window + sync save failure keeps window open WITHOUT calling CancelClose(),
    // even past the 2.5s kCloseTimer window, then closes cleanly once save succeeds.
    bool mgrOpen = false;
    bool mgrSnapshot = false;
    int saveAttempts = 0;
    bool stayedOpenPastTimer = false;
    bool closedAfterSaveOk = false;
    std::thread mgrThread([&] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        lume::platform::windows::NotesPageWindow mgr;
        mgrOpen = mgr.Open(GetModuleHandleW(nullptr),
            [&](const std::wstring& msg) {
                if (msg.find(L"\"snapshot\"") != std::wstring::npos) {
                    mgrSnapshot = true;
                    mgr.Post(LR"({"version":1,"type":"notes-state","enabled":true,"running":true,"windowOpen":true,"locked":false,"material":"frosted-glass","loadStatus":"fresh","error":"","pinnedId":"","desktopIds":[],"notes":[{"id":"n-mgr","title":"Doc","preview":"Item","createdAt":1,"updatedAt":2,"chars":4,"bytes":4}],"result":"snapshot","savedId":"","saved":false})");
                    mgr.Post(LR"({"version":1,"type":"notes-note","id":"n-mgr","title":"Doc","body":"Item","createdAt":1,"updatedAt":2})");
                    SendMessageW(mgr.Handle(), WM_CHAR, L'!', 0);
                    mgr.RequestClose();
                } else if (msg.find(L"\"save\"") != std::wstring::npos) {
                    ++saveAttempts;
                    if (saveAttempts == 1) {
                        mgr.Post(LR"({"version":1,"type":"notes-state","enabled":true,"running":true,"windowOpen":true,"locked":false,"material":"frosted-glass","loadStatus":"loaded","error":"save","pinnedId":"","desktopIds":[],"notes":[{"id":"n-mgr","title":"Doc","preview":"Item","createdAt":1,"updatedAt":2,"chars":4,"bytes":4}],"result":"saved","savedId":"n-mgr","saved":false})");
                    } else {
                        mgr.Post(LR"({"version":1,"type":"notes-state","enabled":true,"running":true,"windowOpen":true,"locked":false,"material":"frosted-glass","loadStatus":"loaded","error":"","pinnedId":"","desktopIds":[],"notes":[{"id":"n-mgr","title":"Doc","preview":"Item!","createdAt":1,"updatedAt":3,"chars":5,"bytes":5}],"result":"saved","savedId":"n-mgr","saved":true})");
                    }
                }
            },
            [&] { closedAfterSaveOk = (saveAttempts >= 2); });
        if (mgrOpen) {
            MSG msg{};
            ULONGLONG waitAfterFailUntil = 0;
            const ULONGLONG hardDeadline = GetTickCount64() + 4500;
            while (mgr.IsOpen() && GetTickCount64() < hardDeadline) {
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (saveAttempts == 1 && waitAfterFailUntil == 0) {
                    waitAfterFailUntil = GetTickCount64() + 2650;
                }
                if (waitAfterFailUntil != 0 && saveAttempts == 1 && GetTickCount64() >= waitAfterFailUntil) {
                    stayedOpenPastTimer = mgr.IsOpen();
                    // Now trigger a retry close that succeeds.
                    mgr.RequestClose();
                }
                Sleep(10);
            }
            mgr.Close();
        }
        CoUninitialize();
    });
    mgrThread.join();
    Expect(mgrOpen && mgrSnapshot && saveAttempts == 2 && stayedOpenPastTimer && closedAfterSaveOk,
           "Manager NotesPageWindow does not arm close timer on sync save failure and closes once retry save succeeds");
    Expect(GetModuleHandleW(L"WebView2Loader.dll") == nullptr,
           "Native NotesPageWindow never loads WebView2Loader.dll");
}

void TestSharedGlassPipeline() {
    using namespace lume::platform::windows;
    struct RestoreDpi {
        DPI_AWARENESS_CONTEXT prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ~RestoreDpi() { if (prev) SetThreadDpiAwarenessContext(prev); }
    } dpiGuard;
    HMODULE glassDll = LoadLibraryW(L"LumeGlass.dll");
    Expect(glassDll != nullptr, "LumeGlass.dll loads beside lume-v2-tests");
    auto resolveFn = [glassDll](const char* name, auto& fn) {
        const FARPROC proc = GetProcAddress(glassDll, name);
        static_assert(sizeof(fn) == sizeof(proc));
        std::memcpy(&fn, &proc, sizeof(fn));
    };
    LumeMaterialStatisticsFn statsFn = nullptr;
    LumeMaterialSetWallpaperFn setWallpaperFn = nullptr;
    resolveFn("LumeMaterialStatistics", statsFn);
    resolveFn("LumeMaterialSetWallpaper", setWallpaperFn);
    Expect(statsFn != nullptr && setWallpaperFn != nullptr,
           "LumeGlass.dll exports statistics and direct wallpaper feed");

    auto waitReleased = [&] {
        LumeMaterialStatisticsData rel{};
        rel.size = sizeof(rel);
        const ULONGLONG releaseDeadline = GetTickCount64() + 3000;
        while (GetTickCount64() < releaseDeadline) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (statsFn(&rel) && rel.users == 0 && rel.renderThreads == 0 &&
                rel.devices == 0 && rel.captures == 0 && rel.sharedBackdropPixels == 0) {
                return true;
            }
            Sleep(10);
        }
        return false;
    };

    const auto desktopIconsVisible = []() {
        const HWND shell = GetShellWindow();
        const HWND progman = shell && lume::IsDesktopHost(shell) ? shell : FindWindowW(L"Progman", nullptr);
        HWND desktopHost = nullptr;
        if (progman && lume::IsDesktopHost(progman) &&
            FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
            desktopHost = progman;
        }
        if (!desktopHost) {
            EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
                if (lume::IsDesktopHost(hwnd) &&
                    FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr)) {
                    *reinterpret_cast<HWND*>(data) = hwnd;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&desktopHost));
        }
        const HWND iconView = desktopHost ? FindWindowExW(desktopHost, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr;
        return iconView != nullptr && IsWindowVisible(iconView) != FALSE;
    };

    DWORD sessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);

    // 1. Attach 8 non-overlapping desktop widgets on the real monitor bounds
    //    with a direct static wallpaper feed and verify shared 1/4-res Kawase
    //    backdrop sampling without per-widget WGC scenes (skipped in headless
    //    Session 0 where DComp/WGC initialization is unavailable).
    const HMONITOR primaryMon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monInfo{sizeof(monInfo)};
    Expect(GetMonitorInfoW(primaryMon, &monInfo) != FALSE, "monitor info available for shared Kawase probe");
    const RECT mon = monInfo.rcMonitor;
    const uint32_t monW = static_cast<uint32_t>((std::max)(1L, mon.right - mon.left));
    const uint32_t monH = static_cast<uint32_t>((std::max)(1L, mon.bottom - mon.top));
    const uint32_t expectedQuarterPx = ((monW + 3u) / 4u) * ((monH + 3u) / 4u);

    std::vector<uint32_t> wallpaperPixels(64u * 64u, 0xff224488u);
    WidgetMaterialRuntime::SetWallpaper(1, mon, wallpaperPixels.data(), 64, 64, 64, 64, 1);

    std::vector<HWND> kawaseOwners;
    std::vector<std::unique_ptr<WidgetMaterialRuntime>> kawaseRuntimes;
    for (int i = 0; i < 8; ++i) {
        const int col = i % 4;
        const int row = i / 4;
        HWND w = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                                 L"SharedKawaseV2Probe", WS_POPUP,
                                 mon.left + 20 + col * 140, mon.top + 20 + row * 130, 60, 50,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Expect(w != nullptr, "shared Kawase probe window created");
        SetLayeredWindowAttributes(w, 0, 1, LWA_ALPHA);
        SetWindowPos(w, lume::DesktopInsertAfter(w), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        kawaseOwners.push_back(w);
        auto rt = std::make_unique<WidgetMaterialRuntime>();
        LumeMaterialParameters p{};
        p.size = sizeof(p);
        p.owner = w;
        p.frosted = 0;
        p.opticalProfile = 6;
        p.lightForeground = 1;
        p.cornerRadius = 8.f;
        p.backdropPreference = LumeMaterialBackdropSharedKawase;
        Expect(rt->Attach(p), "shared Kawase desktop widget attaches");
        kawaseRuntimes.push_back(std::move(rt));
    }

    LumeMaterialStatisticsData ks{};
    ks.size = sizeof(ks);
    bool kawaseReady = false;
    bool session0Fallback = false;
    const ULONGLONG kawaseDeadline = GetTickCount64() + 4000;
    while (GetTickCount64() < kawaseDeadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        bool allReady = true;
        bool anyFallback = false;
        for (const auto& rt : kawaseRuntimes) {
            const auto st = rt->State();
            if (st == WidgetMaterialState::TransparentFallback) {
                anyFallback = true;
                allReady = false;
                break;
            }
            if (st != WidgetMaterialState::Ready) {
                allReady = false;
                break;
            }
        }
        if (sessionId == 0 && anyFallback) {
            session0Fallback = true;
            break;
        }
        if (allReady && statsFn(&ks) && ks.users == 8 && ks.renderThreads == 1 &&
            ks.dwmAcrylicUsers == 0 && ks.sharedBackdropPixels > 0) {
            kawaseReady = true;
            break;
        }
        Sleep(10);
    }
    if (session0Fallback) {
        std::cout << "SKIP shared-kawase: non-interactive session 0 lacks DComp/WGC\n";
    } else {
        Expect(kawaseReady, "8 desktop widgets share 1 Dual Kawase backdrop on 1 render thread");
        if (ks.sharedBackdropPixels != expectedQuarterPx || ks.perScenePixels != 0) {
            std::cerr << "shared-kawase mismatch: actualShared=" << ks.sharedBackdropPixels
                      << " expectedQuarter=" << expectedQuarterPx
                      << " perScene=" << ks.perScenePixels
                      << " captures=" << ks.captures << '\n';
        }
        Expect(ks.sharedBackdropPixels == expectedQuarterPx && ks.perScenePixels == 0,
               "shared Kawase uses 1/4-res monitor backdrop with zero per-widget scenes");
        const bool iconsShown = desktopIconsVisible();
        Expect(iconsShown ? ks.captures <= 1 : ks.captures == 0,
               "shared Kawase keeps WGC captures at 0 without desktop icons (or <=1 shared with icons)");
        std::cout << "shared-kawase users=" << ks.users << " threads=" << ks.renderThreads
                  << " sharedBackdropPx=" << ks.sharedBackdropPixels << " perScenePx=" << ks.perScenePixels
                  << " captures=" << ks.captures << " icons=" << (iconsShown ? 1 : 0) << '\n';
    }

    kawaseRuntimes.clear();
    for (HWND w : kawaseOwners) DestroyWindow(w);
    Expect(waitReleased(), "detaching all shared Kawase widgets releases GPU and thread resources");

    // 2. Attach 8 concurrent DWM Acrylic popup surfaces and verify single-thread
    //    scheduler consolidation (renderThreads == 1, captures == 0, perScenePixels == 0).
    std::vector<HWND> owners;
    std::vector<std::unique_ptr<WidgetMaterialRuntime>> runtimes;
    for (int i = 0; i < 8; ++i) {
        HWND w = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                                 L"SharedGlassV2Probe", WS_POPUP, 40 + i * 20, 40, 120, 80,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Expect(w != nullptr, "glass probe window created");
        owners.push_back(w);
        auto rt = std::make_unique<WidgetMaterialRuntime>();
        LumeMaterialParameters p{};
        p.size = sizeof(p);
        p.owner = w;
        p.frosted = 2;
        p.opticalProfile = 1;
        p.lightForeground = 1;
        p.cornerRadius = 8.f;
        p.backdropPreference = LumeMaterialBackdropPopupDwm;
        Expect(rt->Attach(p), "DWM popup material attaches on shared scheduler");
        runtimes.push_back(std::move(rt));
    }

    LumeMaterialStatisticsData s{};
    s.size = sizeof(s);
    bool ready = false;
    const ULONGLONG deadline = GetTickCount64() + 3000;
    while (GetTickCount64() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (statsFn(&s) && s.users == 8 && s.renderThreads == 1 && s.dwmAcrylicUsers == 8) {
            ready = true;
            break;
        }
        Sleep(10);
    }
    Expect(ready, "8 concurrent glass users share 1 render thread and zero WGC captures");
    Expect(s.captures == 0 && s.perScenePixels == 0,
           "DWM Acrylic popups open zero WGC captures and zero per-widget scenes");

    LumeMaterialStatisticsData v1{};
    v1.size = LumeMaterialStatisticsV1Size;
    Expect(statsFn(&v1) && v1.users == 8, "V1 statistics ABI remains compatible");

    runtimes.clear();
    for (HWND w : owners) DestroyWindow(w);
    Expect(waitReleased(), "detaching all shared glass users stops the single scheduler thread");

    // 3. Regression: destroying an attached owner HWND without calling Detach()
    //    must still retire the active instance, reset GPU state, and exit the scheduler thread.
    const auto verifyOrphanDestroy = [&](uint32_t frosted, uint32_t profile, uint32_t pref) {
        HWND orphanOwner = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
                                           L"OrphanGlassV2Probe", WS_POPUP,
                                           mon.left + 20, mon.top + 20, 60, 50,
                                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Expect(orphanOwner != nullptr, "orphan glass owner created");
        SetLayeredWindowAttributes(orphanOwner, 0, 1, LWA_ALPHA);
        SetWindowPos(orphanOwner, lume::DesktopInsertAfter(orphanOwner), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        auto orphanRt = std::make_unique<WidgetMaterialRuntime>();
        LumeMaterialParameters op{};
        op.size = sizeof(op);
        op.owner = orphanOwner;
        op.frosted = frosted;
        op.opticalProfile = profile;
        op.lightForeground = 1;
        op.cornerRadius = 8.f;
        op.backdropPreference = pref;
        Expect(orphanRt->Attach(op), "orphan regression widget attaches");
        bool orphanActive = false;
        const ULONGLONG startDeadline = GetTickCount64() + 3000;
        while (GetTickCount64() < startDeadline) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (orphanRt->State() == WidgetMaterialState::Ready &&
                statsFn(&s) && s.users == 1 && s.renderThreads == 1) {
                orphanActive = true;
                break;
            }
            Sleep(10);
        }
        Expect(orphanActive, "orphan regression widget reaches active state before owner destruction");
        DestroyWindow(orphanOwner);
        Expect(waitReleased(), "destroying owner without Detach retires active instance and releases GPU/thread");
        orphanRt.reset();
    };

    verifyOrphanDestroy(2, 1, LumeMaterialBackdropPopupDwm);
    if (!session0Fallback) {
        verifyOrphanDestroy(0, 6, LumeMaterialBackdropSharedKawase);
    }

    WidgetMaterialRuntime::ClearWallpaper(1);
    FreeLibrary(glassDll);
}

bool WriteSyntheticH264Mp4(const std::filesystem::path& path) {
    bool ok = false;
    std::thread encoder([&] {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HMODULE mfplat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE mfrw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto load = [](HMODULE m, const char* n, auto& fn) {
            const FARPROC p = m ? GetProcAddress(m, n) : nullptr;
            static_assert(sizeof(fn) == sizeof(p));
            std::memcpy(&fn, &p, sizeof(fn));
        };
        decltype(&MFStartup) startup = nullptr;
        decltype(&MFShutdown) shutdown = nullptr;
        decltype(&MFCreateAttributes) createAttrs = nullptr;
        decltype(&MFCreateMediaType) createMediaType = nullptr;
        decltype(&MFCreateMemoryBuffer) createMemBuf = nullptr;
        decltype(&MFCreateSample) createSample = nullptr;
        decltype(&MFCreateSinkWriterFromURL) createSinkWriter = nullptr;
        load(mfplat, "MFStartup", startup);
        load(mfplat, "MFShutdown", shutdown);
        load(mfplat, "MFCreateAttributes", createAttrs);
        load(mfplat, "MFCreateMediaType", createMediaType);
        load(mfplat, "MFCreateMemoryBuffer", createMemBuf);
        load(mfplat, "MFCreateSample", createSample);
        load(mfrw, "MFCreateSinkWriterFromURL", createSinkWriter);

        bool mfStarted = false;
        if (startup && shutdown && createAttrs && createMediaType && createMemBuf && createSample &&
            createSinkWriter && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE))) {
            mfStarted = true;
            constexpr UINT32 kW = 320;
            constexpr UINT32 kH = 180;
            constexpr UINT32 kFps = 30;
            constexpr LONGLONG kFrameDur = 10000000LL / kFps;

            Microsoft::WRL::ComPtr<IMFAttributes> attrs;
            Microsoft::WRL::ComPtr<IMFSinkWriter> writer;
            Microsoft::WRL::ComPtr<IMFMediaType> outType;
            Microsoft::WRL::ComPtr<IMFMediaType> inType;
            DWORD streamIndex = 0;

            if (SUCCEEDED(createAttrs(&attrs, 1)) &&
                SUCCEEDED(attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE)) &&
                SUCCEEDED(createSinkWriter(path.wstring().c_str(), nullptr, attrs.Get(), &writer)) &&
                SUCCEEDED(createMediaType(&outType)) &&
                SUCCEEDED(outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
                SUCCEEDED(outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264)) &&
                SUCCEEDED(outType->SetUINT32(MF_MT_AVG_BITRATE, 800000)) &&
                SUCCEEDED(outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
                SUCCEEDED(outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base)) &&
                SUCCEEDED(MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, kW, kH)) &&
                SUCCEEDED(MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, kFps, 1)) &&
                SUCCEEDED(MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) &&
                SUCCEEDED(writer->AddStream(outType.Get(), &streamIndex)) &&
                SUCCEEDED(createMediaType(&inType)) &&
                SUCCEEDED(inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
                SUCCEEDED(inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) &&
                SUCCEEDED(inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) &&
                SUCCEEDED(MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, kW, kH)) &&
                SUCCEEDED(MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, kFps, 1)) &&
                SUCCEEDED(MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) &&
                SUCCEEDED(writer->SetInputMediaType(streamIndex, inType.Get(), nullptr)) &&
                SUCCEEDED(writer->BeginWriting())) {
                bool writeOk = true;
                for (int frame = 0; frame < 20 && writeOk; ++frame) {
                    Microsoft::WRL::ComPtr<IMFMediaBuffer> buf;
                    Microsoft::WRL::ComPtr<IMFSample> sample;
                    const DWORD cb = kW * kH * 4;
                    if (FAILED(createMemBuf(cb, &buf)) || FAILED(createSample(&sample))) {
                        writeOk = false;
                        break;
                    }
                    BYTE* raw = nullptr;
                    if (FAILED(buf->Lock(&raw, nullptr, nullptr))) {
                        writeOk = false;
                        break;
                    }
                    const std::uint32_t color = 0xff000000u |
                        (static_cast<std::uint32_t>((frame * 12) & 0xff) << 16) | 0x0040a0u;
                    std::fill_n(reinterpret_cast<std::uint32_t*>(raw),
                                static_cast<std::size_t>(kW) * kH, color);
                    buf->Unlock();
                    buf->SetCurrentLength(cb);
                    sample->AddBuffer(buf.Get());
                    sample->SetSampleTime(static_cast<LONGLONG>(frame) * kFrameDur);
                    sample->SetSampleDuration(kFrameDur);
                    if (FAILED(writer->WriteSample(streamIndex, sample.Get()))) {
                        writeOk = false;
                    }
                }
                if (writeOk && SUCCEEDED(writer->Finalize())) ok = true;
            }
        }
        if (mfStarted && shutdown) shutdown();
        if (mfrw) FreeLibrary(mfrw);
        if (mfplat) FreeLibrary(mfplat);
        if (SUCCEEDED(co)) CoUninitialize();
    });
    encoder.join();
    return ok && std::filesystem::is_regular_file(path) && std::filesystem::file_size(path) > 0;
}

void TestNativeMediaFoundationWallpaper() {
    using namespace lume::platform::windows;
    if (!MpvProcessController::NativeVideoSupported()) {
        std::cout << "SKIP native-mf-wallpaper: Media Foundation unavailable on host\n";
        return;
    }

    const auto displays = EnumerateMpvDisplays();
    Expect(!displays.empty(), "MF wallpaper test requires an enumerated display");
    const std::uint64_t displayId = displays.front().id;

    const auto tempDir = std::filesystem::temp_directory_path() /
        (L"lume-mf-wallpaper-v2-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    std::error_code ec;
    std::filesystem::create_directories(tempDir, ec);
    const auto mp4Path = tempDir / L"sample.mp4";
    const auto jpegPath = tempDir / L"frame0.jpg";
    Expect(WriteSyntheticH264Mp4(mp4Path), "synthesizes test H.264 MP4 via IMFSinkWriter");

    HWND parent = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC",
                                  L"LumeMfWallpaperV2Probe", WS_POPUP, -30000, -30000, 320, 180,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Expect(parent != nullptr, "MF verification parent window created");
    ShowWindow(parent, SW_SHOWNOACTIVATE);

    auto childPids = [parent]() {
        std::vector<DWORD> pids;
        EnumChildWindows(parent, [](HWND child, LPARAM ctx) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(child, &pid);
            if (pid && pid != GetCurrentProcessId()) {
                reinterpret_cast<std::vector<DWORD>*>(ctx)->push_back(pid);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&pids));
        return pids;
    };

    auto pump = [](DWORD ms) {
        const ULONGLONG until = GetTickCount64() + ms;
        do {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(10);
        } while (GetTickCount64() < until);
    };

    {
        MpvProcessController controller((tempDir / L"missing-mpv.exe").wstring(), parent);
        std::atomic<bool> cancel{false};
        controller.SetCancellation(&cancel);

        // 1. Local MP4 playback without mpv.exe
        Expect(controller.Start(displayId, mp4Path.u8string()),
               "MF video wallpaper starts locally without mpv.exe");
        Expect(controller.IsRunning(displayId), "MF video controller reports running");
        Expect(childPids().empty(), "MF video spawns zero external mpv.exe processes");
        Expect(controller.PrivateBytes(displayId) == 0 && !controller.PlayerIdentity(displayId).has_value(),
               "in-process MF video has zero external mpv process identity/commit");

        const std::string diag0 = controller.PlaybackDiagnostics(displayId);
        Expect(diag0.find("backend=mf ") == 0 && diag0.find("size=320x180") != std::string::npos,
               "MF playback diagnostics report backend=mf and native video dimensions");

        pump(200);
        Expect(controller.EnsurePlayback(displayId, false), "MF EnsurePlayback succeeds while playing");
        Expect(controller.SaveFrame(displayId, jpegPath.wstring()) &&
               std::filesystem::is_regular_file(jpegPath, ec) &&
               std::filesystem::file_size(jpegPath, ec) > 256,
               "MF SaveFrame exports GPU video frame as JPEG");

        Expect(controller.Command(displayId, lume::wallpaper::MpvCommand::Pause), "MF pause succeeds");
        pump(60);
        Expect(controller.PlaybackDiagnostics(displayId).find("pause=true") != std::string::npos,
               "MF diagnostics reflect paused state");
        Expect(controller.SetFit(displayId, false) && controller.SetFit(displayId, true),
               "MF fit cover/contain toggles while paused");
        Expect(controller.SetVolume(displayId, 35) && !controller.SetVolume(displayId, 101),
               "MF volume updates within bounds");
        Expect(controller.SetBalancedMode(true) && controller.SetBalancedMode(false),
               "MF balanced mode toggles cleanly without IPC");
        Expect(controller.Command(displayId, lume::wallpaper::MpvCommand::Resume), "MF resume succeeds");
        pump(120);
        Expect(controller.EnsurePlayback(displayId, false), "MF EnsurePlayback succeeds after resume");

        // 2. Encrypted / callback byte-stream playback without mpv.exe
        std::ifstream in(mp4Path, std::ios::binary);
        const std::string mp4Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        Expect(!mp4Bytes.empty(), "synthetic MP4 bytes loaded for stream callback test");

        std::atomic<std::uint64_t> bytesServed{0};
        std::atomic<bool> outOfRange{false};
        lume::platform::windows::wallpaper::StaticImageSource streamSource;
        streamSource.bytes = mp4Bytes.size();
        streamSource.read = [mp4Bytes, &bytesServed, &outOfRange](
            std::uint64_t offset, char* out, std::size_t cap, std::size_t& read) -> bool {
            if (offset > mp4Bytes.size() || cap > mp4Bytes.size() - offset) {
                if (offset > mp4Bytes.size()) outOfRange.store(true);
            }
            if (offset >= mp4Bytes.size()) { read = 0; return true; }
            read = (std::min)(cap, static_cast<std::size_t>(mp4Bytes.size() - offset));
            std::memcpy(out, mp4Bytes.data() + offset, read);
            bytesServed.fetch_add(read, std::memory_order_relaxed);
            return true;
        };

        const std::string prefix = "http://127.0.0.1:4567/mfprobe1234567890/";
        const std::string url = prefix + "video.mp4";
        Expect(controller.AllowMediaUrlPrefix(prefix) && controller.AllowVideoSource(url, streamSource),
               "controller accepts registered protected MF video stream callback");
        Expect(controller.Start(displayId, url) && childPids().empty(),
               "protected MF video plays in-process via IMFByteStream without mpv.exe");

        FILETIME ftCreate0{}, ftExit0{}, ftKernel0{}, ftUser0{};
        GetProcessTimes(GetCurrentProcess(), &ftCreate0, &ftExit0, &ftKernel0, &ftUser0);
        const ULONGLONG wall0 = GetTickCount64();
        pump(450);
        const ULONGLONG wall1 = GetTickCount64();
        FILETIME ftCreate1{}, ftExit1{}, ftKernel1{}, ftUser1{};
        GetProcessTimes(GetCurrentProcess(), &ftCreate1, &ftExit1, &ftKernel1, &ftUser1);
        const auto ftToU64 = [](const FILETIME& ft) {
            return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        };
        const std::uint64_t cpuDelta =
            (ftToU64(ftKernel1) - ftToU64(ftKernel0)) + (ftToU64(ftUser1) - ftToU64(ftUser0));
        const DWORD cpuCount = (std::max)(DWORD{1}, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        const double wallDelta = static_cast<double>((std::max)(ULONGLONG{1}, wall1 - wall0));
        const double cpuPct = (static_cast<double>(cpuDelta) / (wallDelta * 10000.0 * cpuCount)) * 100.0;

        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
        const double wsMb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);

        Expect(controller.EnsurePlayback(displayId, false), "protected MF stream stays healthy across frames");
        Expect(!outOfRange.load() && bytesServed.load() > 0,
               "IMFByteStream serves bounded chunks from callback source");

        const std::string diagStream = controller.PlaybackDiagnostics(displayId);
        const auto framesPos = diagStream.find("frames=");
        Expect(framesPos != std::string::npos, "MF diagnostics expose rendered frame counter");
        const unsigned long long renderedFrames = std::strtoull(diagStream.c_str() + framesPos + 7, nullptr, 10);
        Expect(renderedFrames >= 2, "MF video pacing thread advances frames over sustained playback");

        std::cout << "native-mf-wallpaper " << diagStream
                  << " streamBytes=" << bytesServed.load()
                  << " jpegBytes=" << std::filesystem::file_size(jpegPath, ec)
                  << " wsMb=" << wsMb << " cpuPct=" << cpuPct << '\n';

        controller.Stop(displayId);
        Expect(!controller.IsRunning(displayId) && controller.ActiveDisplays().empty(),
               "MF Stop cleans up player state");
    }

    Expect(GetWindow(parent, GW_CHILD) == nullptr, "MF Stop destroys host child window");
    DestroyWindow(parent);
    std::filesystem::remove_all(tempDir, ec);
    Expect(!std::filesystem::exists(tempDir, ec), "MF test files released and removed with zero lock leaks");
}

void TestUnifiedWidgetEngine() {
    const auto& descriptors = lume::widget::AllWidgetDescriptors();
    Expect(descriptors.size() == 13, "all 13 desktop widgets registered in WidgetDescriptor table");
    std::set<std::string_view> ids, files;
    for (const auto& d : descriptors) {
        Expect(!d.id.empty() && !d.legacyFile.empty() && !d.windowTitle.empty(),
               "widget descriptor has id, legacy file, and localized title");
        Expect(d.limits.minWidth <= d.limits.defaultWidth && d.limits.defaultWidth <= d.limits.maxWidth,
               "widget descriptor width limits are ordered");
        Expect(d.limits.minHeight <= d.limits.defaultHeight && d.limits.defaultHeight <= d.limits.maxHeight,
               "widget descriptor height limits are ordered");
        ids.insert(d.id);
        files.insert(d.legacyFile);
    }
    Expect(ids.size() == 13 && files.size() == 13, "all 13 widget descriptors have unique ids and filenames");
    Expect(lume::widget::FindWidgetDescriptor("clock") != nullptr &&
           lume::widget::FindWidgetDescriptor("pomodoro") != nullptr &&
           lume::widget::FindWidgetDescriptor("organizer") != nullptr &&
           lume::widget::FindWidgetDescriptor("notes") != nullptr &&
           lume::widget::FindWidgetDescriptor("unknown-widget") == nullptr,
           "FindWidgetDescriptor resolves known widgets cleanly");
    Expect(lume::widget::IsKnownWidgetFileName("performance-preferences.json") &&
           lume::widget::IsKnownWidgetFileName("pomodoro-preferences.json.instance-2.json.timer") &&
           !lume::widget::IsKnownWidgetFileName("notes.json") &&
           !lume::widget::IsKnownWidgetFileName("application-settings.json"),
           "widget file classifier covers widget configs and sidecars while excluding non-widget files");

    std::error_code ec;
    const auto tempRoot = std::filesystem::temp_directory_path() /
        (L"lume-v2-widget-engine-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot, ec);
    Expect(std::filesystem::exists(tempRoot, ec), "widget engine temp directory created");

    lume::platform::windows::LocalSettingsFileStore disk;
    const auto bundlePath = (tempRoot / "widgets.json").u8string();
    {
        lume::widget::WidgetBundleStore bundle(disk, bundlePath);
        lume::widget::PreferencesStore perfStore(bundle, lume::widget::DescriptorFor(lume::widget::WidgetKind::Performance).limits);
        lume::widget::PreferencesStore almanacStore(bundle, lume::widget::DescriptorFor(lume::widget::WidgetKind::Almanac).limits);
        auto perf = lume::widget::Defaults(lume::widget::DescriptorFor(lume::widget::WidgetKind::Performance).limits);
        perf.frosted = true;
        perf.width = 410;
        auto alm = lume::widget::Defaults(lume::widget::DescriptorFor(lume::widget::WidgetKind::Almanac).limits);
        alm.locked = true;

        const auto perfFile = (tempRoot / "performance-preferences.json").u8string();
        const auto almanacFile = (tempRoot / "almanac-preferences.json").u8string();
        const auto timerSidecar = (tempRoot / "pomodoro-preferences.json.timer").u8string();
        const auto appFile = (tempRoot / "application-settings.json").u8string();
        Expect(perfStore.Save(perfFile, perf), "WidgetBundleStore saves performance preferences into widgets.json");
        Expect(almanacStore.Save(almanacFile, alm), "WidgetBundleStore saves almanac preferences into widgets.json");
        Expect(bundle.Write(timerSidecar, "{\"version\":1,\"focus\":25}"), "WidgetBundleStore saves sidecar into widgets.json");
        Expect(bundle.Write(appFile, "{\"nonWidget\":true}"), "non-widget files pass through to disk");

        Expect(std::filesystem::exists(tempRoot / "widgets.json", ec), "single widgets.json file written to disk");
        Expect(!std::filesystem::exists(tempRoot / "performance-preferences.json", ec) &&
               !std::filesystem::exists(tempRoot / "almanac-preferences.json", ec) &&
               !std::filesystem::exists(tempRoot / "pomodoro-preferences.json.timer", ec),
               "individual widget preference/sidecar files are not scattered on disk");
        Expect(std::filesystem::exists(tempRoot / "application-settings.json", ec),
               "non-widget file written normally outside bundle");
        Expect(bundle.EntryCount() == 3, "widgets.json tracks 3 compact entries");

        // Legacy file migration path.
        const auto legacyCountdown = (tempRoot / "countdown-preferences.json").u8string();
        auto countdown = lume::widget::Defaults(lume::widget::DescriptorFor(lume::widget::WidgetKind::Countdown).limits);
        std::string countdownEncoded;
        Expect(lume::widget::Encode(countdown, countdownEncoded, lume::widget::DescriptorFor(lume::widget::WidgetKind::Countdown).limits),
               "encode countdown legacy fixture");
        Expect(disk.Write(legacyCountdown, countdownEncoded), "write legacy countdown fixture on disk");
        Expect(bundle.Exists(legacyCountdown), "bundle store detects legacy file fallback");
        Expect(bundle.MigrateLegacyFile(legacyCountdown, true), "MigrateLegacyFile imports and removes legacy file");
        Expect(!std::filesystem::exists(tempRoot / "countdown-preferences.json", ec) && bundle.EntryCount() == 4,
               "migrated legacy file removed from disk and merged into widgets.json");

        // Re-verify WidgetShell-backed sessions wired to WidgetBundleStore.
        lume::shell::WidgetInstances<lume::shell::AlmanacSession> almanacs(
            almanacFile, lume::ui::PageCommand::AlmanacInstanceFirst, lume::ui::PageCommand::AlmanacEnable,
            [](const std::wstring&, bool) {},
            [&bundle](std::string p, lume::shell::AlmanacSession::Notify n) {
                return std::make_unique<lume::shell::AlmanacSession>(
                    GetModuleHandleW(nullptr), std::move(p), std::move(n), [] {}, &bundle);
            },
            [](const lume::shell::AlmanacSession& s) { return s.Snapshot().enabled; }, &bundle);
        lume::shell::PerformanceSession perfSession(
            GetModuleHandleW(nullptr), perfFile, [](const std::wstring&, bool) {}, [] {}, &bundle);

        const auto almReady = almanacs.HandlePage(lume::ui::PageCommand::Ready);
        const auto perfReady = perfSession.HandlePage(lume::ui::PageCommand::Ready);
        Expect(almReady && almReady->find(L"\"type\":\"almanac-state\"") != std::wstring::npos &&
               almReady->find(L"\"locked\":true") != std::wstring::npos,
               "WidgetShell AlmanacSession restores locked state from widgets.json bundle");
        Expect(perfReady && perfReady->find(L"\"type\":\"performance-state\"") != std::wstring::npos &&
               perfReady->find(L"\"material\":\"frosted-glass\"") != std::wstring::npos,
               "WidgetShell PerformanceSession restores frosted state from widgets.json bundle");

        DWORD sessionId = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
        if (sessionId != 0) {
            Expect(almanacs.Restore(), "AlmanacSession Restore succeeds in interactive session");
            const auto enabledReply = almanacs.HandlePage(lume::ui::PageCommand::AlmanacEnable);
            Expect(enabledReply && enabledReply->find(L"\"running\":true") != std::wstring::npos &&
                   almanacs->Running(),
                   "WidgetShell AlmanacSession launches live HWND in interactive session");
            almanacs.HandlePage(lume::ui::PageCommand::AlmanacDisable);
            almanacs.Shutdown();
        }
    }

    // Reload from persisted widgets.json in a fresh store instance.
    lume::widget::WidgetBundleStore reloaded(disk, bundlePath);
    std::string sidecarOut;
    Expect(reloaded.EntryCount() == 4 &&
           reloaded.ReadEntry("pomodoro-preferences.json.timer", sidecarOut) &&
           sidecarOut == "{\"version\":1,\"focus\":25}",
           "fresh WidgetBundleStore reloads all entries atomically from widgets.json");

    std::filesystem::remove_all(tempRoot, ec);
    std::cout << "widget-engine descriptors=13 bundleEntries=4 singleFile=1\n";
}

void TestTaskbarEventDrivenSync() {
    std::error_code ec;
    const auto tempRoot = std::filesystem::temp_directory_path() /
        (L"lume-v2-taskbar-signal-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot, ec);

    const HANDLE dirSignal = FindFirstChangeNotificationW(
        tempRoot.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    Expect(dirSignal && dirSignal != INVALID_HANDLE_VALUE, "FindFirstChangeNotificationW opens status dir handle");

    std::thread writer([&] {
        Sleep(20);
        std::ofstream out(tempRoot / "core-status-1.json", std::ios::binary | std::ios::trunc);
        out << "{\"schemaVersion\":1}";
    });
    const DWORD waited = WaitForSingleObject(dirSignal, 1500);
    writer.join();
    Expect(waited == WAIT_OBJECT_0, "directory change notification wakes immediately on status file write");
    Expect(FindNextChangeNotification(dirSignal) != FALSE, "FindNextChangeNotification rearms cleanly");
    FindCloseChangeNotification(dirSignal);

    struct MockTaskbarPort final : lume::taskbar::ITaskbarPort {
        lume::taskbar::Error Acquire(bool, lume::taskbar::Mode& mode) override { mode = lume::taskbar::Mode::Classic; return lume::taskbar::Error::None; }
        void Release() override {}
        lume::taskbar::Error ReadAutoHide(bool& v) override { v = false; return lume::taskbar::Error::None; }
        lume::taskbar::Error SetAutoHide(bool) override { return lume::taskbar::Error::None; }
        lume::taskbar::Error ReadClassic(std::vector<lume::taskbar::Appearance>& out) override { out.clear(); return lume::taskbar::Error::None; }
        lume::taskbar::Error MakeTransparent(const lume::taskbar::Appearance&) override { return lume::taskbar::Error::None; }
        lume::taskbar::RestoreResult RestoreAppearance(const lume::taskbar::Appearance&) override { return lume::taskbar::RestoreResult::Restored; }
        lume::taskbar::Error StartCore() override { return lume::taskbar::Error::None; }
        bool CoreAlive() const override { return false; }
        lume::taskbar::Error StopCore(bool) override { return lume::taskbar::Error::None; }
    };
    MockTaskbarPort probePort;
    Expect(probePort.StatusSignal() == 0, "ITaskbarPort default StatusSignal is 0");

    lume::platform::windows::TaskbarPaths paths;
    paths.stateFile = (tempRoot / "taskbar-state.json").u8string();
    paths.cacheRoot = tempRoot;
    paths.allowSystemEffects = false;
    lume::platform::windows::TaskbarRuntime runtime(
        paths, [] {}, nullptr,
        [](const lume::platform::windows::TaskbarPaths&, const std::atomic_bool&) {
            return std::make_unique<MockTaskbarPort>();
        });
    Expect(runtime.Apply(lume::taskbar::Preferences{}), "TaskbarRuntime accepts disabled verification state");
    Expect(runtime.Shutdown(), "TaskbarRuntime shuts down cleanly");

    std::filesystem::remove_all(tempRoot, ec);
    std::cout << "taskbar-event-sync dirSignal=1 runtimeShutdown=1\n";
}
}  // namespace

int RunMarkdownOpenccTests();
int RunVisualizerEngineTests();
int RunVisualizerRendererTests();

int main() {
    TestSettingsCodec();
    TestScreenFit();
    TestMusicModel();
    TestMusicProtocol();
    TestNativeMusicProviders();
    TestInProcessMusicHost();
    TestStuckIconExtract();
    TestNativePageUi();
    TestNativeNotesWindow();
    TestSharedGlassPipeline();
    TestNativeMediaFoundationWallpaper();
    TestUnifiedWidgetEngine();
    TestTaskbarEventDrivenSync();
    if (RunMarkdownOpenccTests() != 0) return 1;
    if (RunVisualizerEngineTests() != 0) return 1;
    if (RunVisualizerRendererTests() != 0) return 1;
    std::cout << "lume-v2-tests passed\n";
    return 0;
}