#include "apps/shell/music_provider_account_session.h"
#include "core/music/music_host_protocol.h"
#include "core/music/music_model.h"
#include "core/settings/json_settings_codec.h"
#include "core/window/screen_fit.h"
#include "platform/windows/music_online_provider.h"
#include "platform/windows/music_provider_http.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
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
}  // namespace

int main() {
    TestSettingsCodec();
    TestScreenFit();
    TestMusicModel();
    TestMusicProtocol();
    TestNativeMusicProviders();
    std::cout << "lume-v2-tests passed\n";
    return 0;
}
