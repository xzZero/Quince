#pragma once
// Every externally visible identifier of Quince. Quince may run beside WSM or WSMac, so nothing
// here may equal their values (ports, names, VM name, host-key alias). kCliExe and kPathToolName
// still hold WSMac values until P2 (A1, F3) ports their consumers.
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
inline constexpr const char* kCliExe = "wsmacdbg.exe";
// The user CLI. The CLI CMakeLists regex that reads this line is ported in P2.
inline constexpr const char* kUserCliExe = "quince";
inline constexpr const char* kPathToolName = "wsmacpath";
inline constexpr const char* kShareName = "Quince-share";

} // namespace wsm::product
