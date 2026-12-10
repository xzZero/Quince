#include "wsmac/cli.hpp"

#include "wsm/guest_paths.hpp"

namespace wsmac {

std::string resolve_guest_cwd(const Options& o, const std::wstring& windows_cwd, const std::vector<wsm::runtime::Share>& shares,
                              std::ostream& notice) {
    const std::wstring& win = o.cd ? *o.cd : windows_cwd;
    if (o.cd && *o.cd == L"~") return "~";
    if (o.cd && !o.cd->empty() && o.cd->front() == L'/') return to_utf8(*o.cd);   // a guest path, used as is
    if (o.cd && o.cd->compare(0, 2, L"~/") == 0) return to_utf8(*o.cd);           // in the guest home (L-223)
    if (const auto guest = wsm::runtime::windows_to_guest(shares, win)) return *guest;
    notice << "wsmac: " << wsm::runtime::not_shared_message(to_utf8(win)) << "; starting in ~\n";
    return "~";
}

} // namespace wsmac
