// Every test must run with its temp, data, config, cache and runtime dirs under QUINCE_DEV_ROOT.
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

int main() {
    const std::string root = QUINCE_DEV_ROOT;
    int bad = 0;
    auto check = [&](const std::string& name, const std::string& value) {
        if (value != root && value.rfind(root + "/", 0) != 0) {
            std::cerr << name << " escapes " << root << ": " << value << "\n";
            bad = 1;
        }
    };
    check("temp_directory_path", std::filesystem::temp_directory_path().string());
    for (const char* v : {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) {
        const char* value = std::getenv(v);
        check(v, value ? value : "(unset)");
    }
    // The owner's real session must not leak in.
    for (const char* v : {"QUINCE_ROOT", "WAYLAND_DISPLAY", "DISPLAY"}) {
        if (std::getenv(v)) {
            std::cerr << v << " must be unset in tests\n";
            bad = 1;
        }
    }
    // The T2 dirs hold real installs: no test may use them (I20).
    for (const char* v : {"TMPDIR", "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) {
        const char* value = std::getenv(v);
        const std::string t2 = root + "/t2";
        if (value && (std::string(value) == t2 || std::string(value).rfind(t2 + "/", 0) == 0)) {
            std::cerr << v << " is under " << t2 << ": " << value << "\n";
            bad = 1;
        }
    }
    return bad;
}
