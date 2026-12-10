#pragma once
#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace wsm::services {

// Clipboard content an app marked as private (TD-35): password managers and Windows' own
// password reveal set ExcludeClipboardContentFromMonitorProcessing, or set
// CanIncludeInClipboardHistory / CanUploadToCloudClipboard to 0. Such content never goes to
// macOS. The DWORDs are nullopt when the format is absent.
bool clipboard_content_private(bool exclude_monitor_format_present, std::optional<DWORD> can_include_in_history,
                               std::optional<DWORD> can_upload_to_cloud);

// Bidirectional Windows Clipboard Bridge
class ClipboardBridge {
public:
    ClipboardBridge();
    ~ClipboardBridge();

    using TextCallback = std::function<void(const std::string& utf8_text)>;

    bool start(TextCallback on_host_clipboard_change);
    void stop();
    // Puts text on Windows' clipboard from the monitor thread (it owns the clipboard window).
    // False when sharing is off or the bridge isn't running.
    bool set_host_text(const std::string& utf8_text);
    std::string get_host_text() const;
    // Off: nothing is forwarded in either direction (Settings, runtime\config\clipboard-off).
    void set_enabled(bool on);
    bool enabled() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace wsm::services
