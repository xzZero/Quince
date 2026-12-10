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
    for (const char* v : {"XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"}) {
        const char* value = std::getenv(v);
        check(v, value ? value : "(unset)");
    }
    return bad;
}
