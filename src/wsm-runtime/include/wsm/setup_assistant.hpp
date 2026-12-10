#pragma once
#include "wsm/macos_profile.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace wsm::runtime {
enum class SetupAssistantStep { Unknown, Country, Update, Account, AccountMenu, AccountConfirm, AgeRange, AppleAccount, FileVault, FileVaultConfirm, Welcome, WelcomePending, Analytics };
struct SetupAssistantAction { SetupAssistantStep step = SetupAssistantStep::Unknown; int x = 0, y = 0; };
// Only recognize known setup screens; unknown screens must never cause an automatic click.
SetupAssistantAction recognize_setup_assistant(const uint8_t* rgb, int width, int height);
// Any screen with Setup Assistant's centered white card (also screens and languages without a
// template). Read-only evidence: never a reason to click. `min_level`: the card's lowest channel
// value; Tahoe's card is white (246), Sequoia's light grey 236,236,236 (V2 T2), hence
// kGreyCardLevel for versions without templates.
inline constexpr int kGreyCardLevel = 230;
bool setup_assistant_card_visible(const uint8_t* rgb, int width, int height, int min_level = 246);
// macOS Recovery's dark desktop with its menu bar. Keys meant for Recovery (Esc, Shift+Cmd+T)
// are sent only when this holds, never to Setup Assistant or a screen still booting.
bool recovery_screen_visible(const uint8_t* rgb, int width, int height);
// Recovery Terminal's window in one of the profile's background colours over > 5 % of the screen.
bool terminal_background_seen(const uint8_t* rgb, int width, int height, const std::vector<Rgb>& backgrounds);
// Colour-independent sign of a new window (L-311): the most common colour among the pixels that
// changed since `before` covers > 10 % of the screen (an open menu covers less). That colour, else nullopt.
std::optional<Rgb> new_uniform_area(const uint8_t* before, const uint8_t* after, int width, int height);
// The text clusters [x0, x1) in the menu bar (top 2 % of the screen), left to right.
std::vector<std::pair<int, int>> menu_title_spans(const uint8_t* rgb, int width, int height);
// The centre of the title nearest x, if it is at most `tolerance` pixels away.
std::optional<int> menu_title_near(const std::vector<std::pair<int, int>>& spans, int x, int tolerance);
// Failure evidence: the screen's five most common colours with their share, "r,g,b N%; ...".
std::string screen_colour_summary(const uint8_t* rgb, int width, int height);
// Read-only states have no safe button and must never result in a mouse click.
inline bool setup_action_clickable(SetupAssistantStep step) {
    return step != SetupAssistantStep::Unknown && step != SetupAssistantStep::Country && step != SetupAssistantStep::WelcomePending;
}
inline bool welcome_restart_due(bool new_install, bool already_attempted, int stable_seconds) {
    return new_install && !already_attempted && stable_seconds >= 120;
}
// The disk image counts as quiet while it has grown at most 16 MB since `quiet_base`: an idle
// Sequoia Setup Assistant still adds one 64 KB qcow2 cluster about every minute (V2 T2), so
// "not grown at all for 2 minutes" never held there; an install writes far more.
inline bool disk_still_quiet(uint64_t quiet_base, uint64_t now) {
    return now <= quiet_base + 16ull * 1024 * 1024;
}
// Recovery's Terminal shortcut worked: Terminal is seen and the screen signature changed from the
// settled (non-zero) one. The new signature may be 0: Sequoia's dark Terminal over its dark
// desktop leaves too few colours for a "UI" signature (V2 T2).
inline bool terminal_shortcut_worked(uint64_t before_sig, uint64_t after_sig, bool terminal_seen) {
    return terminal_seen && after_sig != before_sig;
}
// Recover a first sign-in stall when WSM's SSH account and passwordless sudo already work
// (meaning offline setup succeeded), but macOS has not reached a signed-in Finder desktop
// and no recognised clickable Setup Assistant prompt has made progress for 180 s (or
// WelcomePending has been stable for 120 s). Strictly bounded to one graceful restart on a new install.
inline bool first_sign_in_restart_due(bool new_install, bool already_attempted,
                                      int welcome_pending_seconds, int ssh_stalled_seconds) {
    return welcome_restart_due(new_install, already_attempted, welcome_pending_seconds) ||
           (new_install && !already_attempted && ssh_stalled_seconds >= 180);
}
}
