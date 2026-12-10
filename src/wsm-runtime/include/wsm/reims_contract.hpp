#pragma once
// The reims-ctl that WSMac is written against (docs/reims-ctl-contract.md). The revision is the
// pinned reims-vgpu checkout (plan Global Constraints "Pins"); B1 moves it to scripts/reims-pins.env
// and checks both agree.
namespace wsm::runtime {

inline constexpr const char* kReimsRev = "3731afd9b13416a24f74ec27a90b3913aef2dcc0";
// `reims-ctl --version` at kReimsRev: clap's "<name> <CARGO_PKG_VERSION>" (crates/reims-ctl/
// Cargo.toml version = "0.1.0"). Read from source; B1 Step 3 confirms it on the built binary.
inline constexpr const char* kReimsCtlVersion = "reims-ctl 0.1.0";

} // namespace wsm::runtime
