#include "wsm/qmp_unix.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <nlohmann/json.hpp>

static bool read_line(int socket, std::string& out) {
    out.clear(); char c;
    while (recv(socket, &c, 1, 0) == 1) {
        if (c == '\n') return true;
        if (c != '\r') out += c;
    }
    return false;
}
static void respond(int socket, const char* text) { send(socket, text, std::strlen(text), MSG_NOSIGNAL); }

int main() {
    const auto path = (std::filesystem::temp_directory_path() /
        ("wsm-qmp-input-test-" + std::to_string(getpid()) + ".sock")).string();
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    if (std::filesystem::exists(path) || path.size() >= sizeof(address.sun_path)) return 1;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 1)) return 1;
    bool pressed = false, rejected_release = false, retried_release = false;
    std::thread server([&] {
        int client = accept(listener, nullptr, nullptr);
        timeval timeout{3, 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        respond(client, "{\"QMP\":{}}\n");
        std::string request;
        if (read_line(client, request)) respond(client, "{\"return\":{}}\n");
        if (read_line(client, request)) {
            pressed = request.find("\"down\":true") != std::string::npos;
            respond(client, "{\"return\":{}}\n");
        }
        if (read_line(client, request)) {
            rejected_release = request.find("\"down\":false") != std::string::npos;
            respond(client, "{\"error\":{\"class\":\"GenericError\",\"desc\":\"simulated\"}}\n");
        }
        retried_release = read_line(client, request) && request.find("\"down\":false") != std::string::npos;
        if (retried_release) respond(client, "{\"return\":{}}\n");
        close(client);
    });
    const bool result = wsm::core::QmpUnixClient(path).send_key_combo({"ctrl", "c"}, 0);
    server.join(); close(listener);
    std::error_code ec; std::filesystem::remove(path, ec);
    if (!pressed || !rejected_release || !retried_release || result) return 1;
    std::cout << "QMP retries a rejected key release and reports the original error.\n";

    // Injection: names and paths are data, never JSON. A filename with quote, backslash and
    // newline reaches the server byte for byte.
    const std::string nasty = "/t/a\"b\\c\nd\",\"x\":1}";
    const auto path2 = path + "2";
    std::memcpy(address.sun_path, path2.c_str(), path2.size() + 1);
    int l2 = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (l2 < 0 || bind(l2, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(l2, 4)) return 1;
    std::string seen; bool one_line = false;
    std::thread server2([&] {
        {
            int c = accept(l2, nullptr, nullptr);
            timeval timeout{3, 0};
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            std::string req;
            respond(c, "{\"QMP\":{}}\n");
            if (read_line(c, req)) respond(c, "{\"return\":{}}\n");
            if (read_line(c, req)) {
                auto j = nlohmann::json::parse(req, nullptr, false);
                one_line = !j.is_discarded() && j["arguments"].size() == 4;
                if (one_line) seen = j["arguments"]["filename"];
                respond(c, "{\"return\":{}}\n");
            }
            close(c);
        }
    });
    std::string err;
    bool ok1 = wsm::core::QmpUnixClient(path2).capture_screendump_ppm(nasty, err);
    server2.join();
    bool echoed1 = seen == nasty;
    close(l2); std::filesystem::remove(path2, ec);
    if (!ok1 || !one_line || !echoed1) { std::cerr << "screendump filename did not round-trip\n"; return 1; }

    // Invalid qcode or button: refused before any connect (a listener that never accepts would
    // otherwise stall the greeting read for the full 2 s).
    int dead = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const auto path3 = path + "3";
    std::memcpy(address.sun_path, path3.c_str(), path3.size() + 1);
    if (dead < 0 || bind(dead, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(dead, 4)) return 1;
    wsm::core::QmpUnixClient dc(path3);
    auto t0 = std::chrono::steady_clock::now();
    bool refused = !dc.send_key_combo({"a\"}]}"}, 0) && !dc.send_key_qcode("Shift") && !dc.send_key_combo({""}, 0)
                   && !dc.send_mouse_click(1, 1, "left\"}") && !dc.send_mouse_click(1, 1, "");
    bool fast = std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500);
    bool builder_refuses = wsm::core::build_input_key_event_cmd({{"a\"", true}}).empty()
                           && !wsm::core::build_input_key_event_cmd({{"ctrl", true}}).empty();
    // timeout 0 is clamped, not "forever": a silent server ends the call.
    t0 = std::chrono::steady_clock::now();
    std::string resp;
    bool zero_failed = !dc.execute("{\"execute\":\"x\"}", resp, 0);
    bool zero_bounded = std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2);
    close(dead); std::filesystem::remove(path3, ec);
    if (!refused || !fast || !builder_refuses || !zero_failed || !zero_bounded) { std::cerr << "input validation/deadline failed\n"; return 1; }
    std::cout << "QMP filenames, qcodes and buttons are data; timeouts are bounded.\n";
}
