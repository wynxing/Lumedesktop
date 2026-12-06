#include "apps/shell/music_provider_account_session.h"
#include "core/music/music_host_protocol.h"
#include "core/music/music_model.h"
#include "core/settings/json_settings_codec.h"
#include "core/window/screen_fit.h"
#include "platform/windows/music_online_provider.h"
#include "platform/windows/music_provider_http.h"

#include "platform/windows/music_host_client.h"
#include "platform/windows/organizer/organizer_icon_client.h"

#include <atomic>
#include <chrono>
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
    Json secrets = Json::object();
    const auto qishuiReply = ExecuteProvider(Provider::Qishui, Operation::Begin, secrets, {});
    Expect(qishuiReply.status == "error" && qishuiReply.error == "unsupported",
           "qishui auth executes natively and reports unsupported without Node");

    bool onlineUnsupported = false;
    try {
        (void)lume::music::online::Execute(Provider::Qishui, "home", Json::object(), Json::object(), {});
    } catch (const std::runtime_error& err) {
        onlineUnsupported = std::string(err.what()) == "unsupported";
    }
    Expect(onlineUnsupported, "qishui online query reports unsupported natively");

    lume::shell::MusicProviderAccountOptions options;
    options.load = [](Provider) { return Json::object(); };
    options.save = [](Provider, const Json&) {};
    options.clear = [](Provider) {};
    lume::shell::MusicProviderAccountSession session(options);
    session.HandlePage({"begin", Provider::Qishui, 1});
    bool reachedError = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto text = session.State();
        const auto state = Json::parse(text.begin(), text.end());
        const auto& qishui = state.at("accounts").at(3);
        if (qishui.at("status") == "error") {
            Expect(qishui.at("error") == "unsupported",
                   "account session surfaces native unsupported status for qishui");
            reachedError = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    Expect(reachedError, "account session completes qishui begin natively");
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
}  // namespace

int main() {
    TestSettingsCodec();
    TestScreenFit();
    TestMusicModel();
    TestMusicProtocol();
    TestNativeMusicProviders();
    TestInProcessMusicHost();
    TestStuckIconExtract();
    std::cout << "lume-v2-tests passed\n";
    return 0;
}
