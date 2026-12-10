// Clipboard privacy (TD-35): copies a password manager marks as private never reach macOS.
#include "wsm/services.hpp"

#include <windows.h>

#include <iostream>
#include <optional>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using wsm::services::clipboard_content_private;
    const std::optional<DWORD> none;
    // ExcludeClipboardContentFromMonitorProcessing present: private, whatever else is set.
    CHECK(clipboard_content_private(true, none, none));
    CHECK(clipboard_content_private(true, 1, 1));
    // CanIncludeInClipboardHistory or CanUploadToCloudClipboard set to 0: private.
    CHECK(clipboard_content_private(false, 0, none));
    CHECK(clipboard_content_private(false, none, 0));
    CHECK(clipboard_content_private(false, 1, 0));
    CHECK(clipboard_content_private(false, 0, 1));
    // Otherwise ordinary content.
    CHECK(!clipboard_content_private(false, 1, 1));
    CHECK(!clipboard_content_private(false, none, none));
    CHECK(!clipboard_content_private(false, 1, none));

    // A bridge that is off forwards nothing and writes nothing.
    wsm::services::ClipboardBridge bridge;
    CHECK(bridge.enabled());
    bridge.set_enabled(false);
    CHECK(!bridge.enabled() && !bridge.set_host_text("not while off"));
    std::cout << "wsmac_clipboard_tests passed\n";
    return 0;
}
