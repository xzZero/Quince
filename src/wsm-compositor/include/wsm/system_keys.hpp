#pragma once
// KB-1 [keyboard] captureSystemKeys: the keys a low-level keyboard hook takes from Windows while
// a WSMac window has focus, so macOS gets them instead (Alt+Tab, Win+Tab, Win+D, the Windows
// key alone ...). Pure logic; the hook itself is in compositor.cpp.
#include <windows.h>

#include <bitset>
#include <cstdint>

namespace wsm::compositor {

class SystemKeyCapture {
public:
    // One key event seen by the hook. true: take it from Windows (the hook then gives it to the
    // focused window). alt: Alt is down (LLKHF_ALTDOWN). focused: a WSMac window has focus.
    // *repeat: a press of a key already taken (auto-repeat).
    bool take(uint32_t vk, bool up, bool alt, bool focused, bool* repeat = nullptr) {
        if (repeat) *repeat = false;
        if (vk >= 256) return false;
        if (!focused) {   // never while no WSMac window has focus
            taken_.reset();
            win_down_ = false;
            return false;
        }
        const bool win = vk == VK_LWIN || vk == VK_RWIN;
        if (up) {
            // Only a release whose press was taken: Windows must see the release of a press it saw.
            if (!taken_[vk]) return false;
            taken_[vk] = false;
            if (win) win_down_ = taken_[VK_LWIN] || taken_[VK_RWIN];
            return true;
        }
        if (taken_[vk]) {
            if (repeat) *repeat = true;
            return true;
        }
        // The Windows key (Start), Win plus a key except L (Win+L locks Windows and cannot be
        // captured), Alt+Tab and Alt+Esc (window switching). Alt+F4 stays Windows' close.
        if (!(win || (win_down_ && vk != 'L') || (alt && (vk == VK_TAB || vk == VK_ESCAPE)))) return false;
        taken_[vk] = true;
        if (win) win_down_ = true;
        return true;
    }

private:
    std::bitset<256> taken_;   // presses taken whose release has not come yet
    bool win_down_ = false;    // a Windows key press was taken (Windows does not know it is down)
};

} // namespace wsm::compositor
