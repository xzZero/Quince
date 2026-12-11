#pragma once
// Every externally visible identifier of Quince. Quince may run beside WSM or WSMac, so nothing
// here may equal their values (ports, names, VM name, host-key alias).
#include <cstdint>

namespace wsm::product {

inline constexpr uint16_t kApiPort = 17621;
inline constexpr uint16_t kWebDavPort = 17622;
inline constexpr int kSshDefaultPort = 2422;
inline constexpr int kSshRangeFirst = 54222;
inline constexpr int kSshRangeLast = 54321;

inline constexpr const char* kVmName = "quince-default";

inline constexpr const char* kRootEnvVar = "QUINCE_ROOT";
inline constexpr const char* kDataDirName = "quince";

inline constexpr const char* kGuestHostKeyAlias = "quince-guest";

inline constexpr const char* kDaemonExe = "quinced";
inline constexpr const char* kDaemonUnit = "quinced.service";
inline constexpr const char* kDaemonLock = "quinced.lock";
inline constexpr const char* kManagerExe = "quince-manager";
inline constexpr const char* kLauncherExe = "quince-launch";
inline constexpr const char* kCliExe = "quince-debug";
// The user CLI; src/wsmac-cli/CMakeLists.txt reads this line for the exe name.
inline constexpr const char* kUserCliExe = "quince";
inline constexpr const char* kPathToolName = "quincepath";
inline constexpr const char* kShareName = "Quince-share";
inline constexpr const char* kAppIdPrefix = "quince.";
inline constexpr const char* kManagerAppId = "io.github.xzzero.Quince";
inline constexpr const char* kQuitMarker = "quinced.quitting";

} // namespace wsm::product
