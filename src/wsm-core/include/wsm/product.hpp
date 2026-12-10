#pragma once
// Every externally visible identifier of Quince. Quince may run beside WSM or WSMac, so nothing
// here may equal their values (ports, names, VM name, host-key alias). Constants that still hold
// WSMac values (kFallbackRoot, window classes, kCliExe, kPathToolName) are dead until their
// consumers are ported (P1-P3).
#include <cstdint>

namespace wsm::product {

inline constexpr uint16_t kApiPort = 17621;
inline constexpr uint16_t kWebDavPort = 17622;
inline constexpr int kSshDefaultPort = 2422;
inline constexpr int kSshRangeFirst = 54222;
inline constexpr int kSshRangeLast = 54321;

inline constexpr const char* kVmName = "quince-default";

inline constexpr const wchar_t* kRootEnvVar = L"QUINCE_ROOT";
inline constexpr const wchar_t* kDataDirName = L"quince";
inline constexpr const wchar_t* kFallbackRoot = L"C:\\WSMac";

inline constexpr const wchar_t* kManagerWindowClass = L"WsmacNativeManagerWindow";
inline constexpr const wchar_t* kSessionWatcherClass = L"WsmacSessionWatcher";

inline constexpr const char* kGuestHostKeyAlias = "quince-guest";

inline constexpr const wchar_t* kDaemonExe = L"quinced";
inline constexpr const wchar_t* kManagerExe = L"quince-manager";
inline constexpr const wchar_t* kLauncherExe = L"quince-launch";
inline constexpr const wchar_t* kCliExe = L"wsmacdbg.exe";
// The user CLI. The CLI CMakeLists regex that reads this line is ported in P2.
inline constexpr const wchar_t* kUserCliExe = L"quince";
inline constexpr const char* kPathToolName = "wsmacpath";

} // namespace wsm::product
