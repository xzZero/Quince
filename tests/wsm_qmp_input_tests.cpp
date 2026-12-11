#include "wsm/qmp_unix.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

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
}
