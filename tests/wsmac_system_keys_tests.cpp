// KB-1 [keyboard] captureSystemKeys: which keys the low-level hook takes from Windows and gives
// to the focused WSMac window. Pure logic only: no hook is installed here.
#include "wsm/system_keys.hpp"

#include <windows.h>

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::compositor::SystemKeyCapture;

int main() {
    // Alt+Tab, Alt+Shift+Tab, Alt+Esc: the Tab or Esc is taken (Alt itself reaches the window).
    {
        SystemKeyCapture c;
        CHECK(!c.take(VK_MENU, false, false, true));
        CHECK(c.take(VK_TAB, false, true, true));
        CHECK(c.take(VK_TAB, true, true, true));      // its release too
        CHECK(c.take(VK_ESCAPE, false, true, true) && c.take(VK_ESCAPE, true, true, true));
        CHECK(!c.take(VK_TAB, false, false, true));    // plain Tab: Windows delivers it anyway
        CHECK(!c.take(VK_ESCAPE, false, false, true));
        CHECK(!c.take(VK_F4, false, true, true));      // Alt+F4 stays Windows' close (A2-5, L-119)
    }
    // The Windows key alone (Start) and Win+Tab, Win+D, Win+E ...: taken, and the Windows key's
    // release too, so Start never opens.
    {
        SystemKeyCapture c;
        CHECK(c.take(VK_LWIN, false, false, true));
        CHECK(c.take(VK_TAB, false, false, true) && c.take(VK_TAB, true, false, true));
        CHECK(c.take('D', false, false, true) && c.take('D', true, false, true));
        CHECK(c.take(VK_LWIN, true, false, true));
        CHECK(!c.take('D', false, false, true));        // Win is up again: a plain D
        CHECK(c.take(VK_RWIN, false, false, true) && c.take('E', false, false, true));
        CHECK(c.take('E', true, false, true) && c.take(VK_RWIN, true, false, true));
    }
    // Win+L locks Windows and cannot be captured: never taken, so Windows still sees it.
    {
        SystemKeyCapture c;
        CHECK(c.take(VK_LWIN, false, false, true));
        CHECK(!c.take('L', false, false, true) && !c.take('L', true, false, true));
        CHECK(c.take(VK_LWIN, true, false, true));
    }
    // Never takes a key while no WSMac window has focus, and never takes a release whose press
    // Windows saw (Windows would think the key is still held).
    {
        SystemKeyCapture c;
        CHECK(!c.take(VK_LWIN, false, false, false));
        CHECK(!c.take(VK_TAB, false, true, false));
        CHECK(!c.take(VK_LWIN, true, false, true));     // focus came back while Win was held: Windows gets the release
        CHECK(!c.take(VK_TAB, true, true, true));
        CHECK(c.take(VK_LWIN, false, false, true));
        CHECK(!c.take(VK_LWIN, true, false, false));    // focus lost with Win held: nothing is taken any more
        CHECK(!c.take('D', false, false, true));        // and the Win state was forgotten
    }
    // Auto-repeat of a taken key: still taken, flagged as a repeat for the window message.
    {
        SystemKeyCapture c;
        bool repeat = true;
        CHECK(c.take(VK_TAB, false, true, true, &repeat) && !repeat);
        CHECK(c.take(VK_TAB, false, true, true, &repeat) && repeat);
        CHECK(c.take(VK_TAB, true, true, true, &repeat) && !repeat);
    }
    std::cout << "wsmac_system_keys_tests passed\n";
    return 0;
}
