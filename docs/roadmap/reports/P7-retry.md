# P7 retry: iOS Simulator with 12 GB and 6 vCPU (2026-12-12)

Result: the Simulator boots, but data migration fails and the screen is corrupted on the reims GPU. Shipped as
experimental in 0.1.0-beta.3. The remaining blocker is the Simulator's graphics (SimMetalHost) on reims: 0.2.0 work.

## Setup

- Host: Precision 7520, 8 threads, 46 GB RAM.
- Guest: Tahoe 26.7.3, an overlay of the golden `tahoe-2026-12-11`; 12 GB RAM, 6 vCPU; GPU "AMD - Quadro M2200", Metal 3, 4.2 GB.
- Xcode 26.6 (17F113), iOS 26.5 (23F77), device iPhone 17.

## Results

| Step | Result |
| --- | --- |
| Boot 1 (new device) | `bootstatus` terminal after 25:30 (1541 s): "Data Migration Failed". `LaunchServicesMigrator` ran for most of it (929 of the status samples). |
| `simctl openurl https://example.com` | Timed out (NSPOSIXErrorDomain 60). |
| Boot 2 | Terminal after 52 s: "Data Migration Failed". |
| Boot 3 | Terminal after 55 s: "Data Migration Failed". |

Screenshots of boot 1: at the end, the Apple logo; +2 to 6 min, a spinner; +8 min, a garbled strip at the top; +12 min,
the whole screen is corrupted teal noise (SpringBoard draws, but the image is broken).
Guest `top` 2 min after boot 3: `diskimagesiod` 141 % CPU, SpringBoard 36 %.

## Compared with spike S2.7

S2.7 (8 GB guest) never reached a terminal status in 54 minutes ([S2.7-ios-simulator.md](S2.7-ios-simulator.md)).
The extra CPU and RAM fixed the boot stall. Apps cannot be used yet because of the corrupted screen.

## Evidence

Kept locally in `.quince-dev/t2/p7-2026-12-12` (not in the repository).
