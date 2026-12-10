#pragma once
// Every externally visible identifier of WSMac. WSMac installs and runs beside WSM, so nothing
// here may equal a WSM value (ports, names, window classes, registry values, update feed).
#include <cstdint>

namespace wsm::product {

inline constexpr uint16_t kApiPort = 17521;
inline constexpr uint16_t kWebDavPort = 17522;
inline constexpr int kSshDefaultPort = 2322;
inline constexpr int kSshRangeFirst = 53222;
inline constexpr int kSshRangeLast = 53321;

inline constexpr const char* kVmName = "wsmac-default";

inline constexpr const wchar_t* kRootEnvVar = L"WSMAC_ROOT";
inline constexpr const wchar_t* kDataDirName = L"WSMac";
inline constexpr const wchar_t* kFallbackRoot = L"C:\\WSMac";

inline constexpr const wchar_t* kRunValueName = L"WSMac";
inline constexpr const wchar_t* kProgIdPrefix = L"WSMac.";
inline constexpr const wchar_t* kAumidPrefix = L"WSMac.App.";
inline constexpr const char* kAumidPrefixUtf8 = "WSMac.App.";
inline constexpr const wchar_t* kStartMenuFolder = L"WSMac Apps";

inline constexpr const wchar_t* kManagerWindowClass = L"WsmacNativeManagerWindow";
inline constexpr const wchar_t* kTrayWindowClass = L"WSMac.Runtime.Tray";
inline constexpr const wchar_t* kSessionWatcherClass = L"WsmacSessionWatcher";
inline constexpr const wchar_t* kRootlessWindowClass = L"WsmacRootlessWindowClass";

inline constexpr const wchar_t* kDaemonMutex = L"Local\\WSMac.wsmacd";
inline constexpr const wchar_t* kManagerMutex = L"Local\\WSMac.WsmacManager";
// L-326: exists from a Quit request until wsmacd exits, so a Manager started meanwhile waits.
inline constexpr const wchar_t* kQuittingEvent = L"Local\\WSMac.Quitting";
inline constexpr const char* kGuestHostKeyAlias = "wsmac-guest";

inline constexpr const wchar_t* kDaemonExe = L"wsmacd.exe";
inline constexpr const wchar_t* kManagerExe = L"WsmacManager.exe";
inline constexpr const wchar_t* kLauncherExe = L"wsmaclaunch.exe";
inline constexpr const wchar_t* kCliExe = L"wsmacdbg.exe";
// The user CLI (P2). src/wsmac-cli/CMakeLists.txt reads its output name from this line.
inline constexpr const wchar_t* kUserCliExe = L"wsmac.exe";
inline constexpr const char* kPathToolName = "wsmacpath";

inline constexpr const wchar_t* kUpdateRepo = L"/repos/xzZero/WSMac/releases/latest";
inline constexpr const char* kWingetId = "xzZero.WSMac";
inline constexpr bool kUpdaterEnabled = false;  // P0: updates are disabled, no network call is made.
// Installers are downloaded only from here (review item 3).
inline constexpr const char* kReleaseDownloadPrefix = "https://github.com/xzZero/WSMac/releases/download/";
// The Authenticode signer (certificate subject name) an installer must carry. Not decided yet:
// while empty, no update installs (the check fails closed). Set it with code signing (P8).
inline constexpr const wchar_t* kUpdatePublisher = L"";

} // namespace wsm::product
