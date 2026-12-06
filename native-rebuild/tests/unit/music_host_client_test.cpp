#include "platform/windows/music_host_client.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {
void Expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
}

int main() {
    lume::music::MusicHostClient client({});
    Expect(!client.Running(), "a new host is stopped");
    std::string latest;
    Expect(client.Start([&](std::string event) { latest = std::move(event); }),
        "the in-process host starts without an executable");
    Expect(client.Running(), "start leaves the host running");
    Expect(client.Send(R"({"version":1,"session":"client","sequence":1,"action":"hello"})"),
        "hello reaches the in-process host");
    Expect(latest.find("\"status\":\"empty\"") != std::string::npos, "hello returns empty status");
    Expect(client.Send(R"({"version":1,"session":"client","sequence":2,"action":"close"})"),
        "close reaches the in-process host");
    Expect(latest.find("\"status\":\"closed\"") != std::string::npos, "close returns closed status");
    Expect(!client.Running(), "close stops the host");
    client.Stop();
    Expect(!client.Running(), "stop is safe when the host is already stopped");
    std::cout << "music host client in-process passed\n";
    return 0;
}
