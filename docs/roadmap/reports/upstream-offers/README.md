# Upstream offers to WSM (P8-7)

Security fixes made in WSMac that are worth offering to upstream WSM
([mxhm11cr/WSM](https://github.com/mxhm11cr/WSM)). **Nothing here has been posted.** The owner
decides what to offer, how, and when. No issue, pull request or message has been sent.

- **Base:** WSM `upstream/main` `92e4b99` ("Release WSM 0.2.6 ..."), the merge base of WSMac.
- **Sources:** `git log upstream/main..origin/release/0.1.0-alpha.2`, the P1 report
  (`docs/roadmap/reports/P1.md`), the WSM analysis (`docs/wsm-analysis/WSM-architecture.md`,
  section 9, TD-xx), and the security reviews (`security-review-P3-P8a.md`, `security-review-A2.md`).
- **Prepared:** 2026-12-10, on a host only. Nothing was built or run, and no VM was used.

## How to read this folder

- `wsm-0.2.6/`: five patches written against WSM 0.2.6's own code (`git format-patch`). Each one
  is small and self-contained. They are reduced ports of the WSMac fixes, not the WSMac commits.
- `reference/`: the WSMac commits for the larger fixes (`git format-patch`, `src/` and `tests/`
  only), one file per topic. They do **not** apply to WSM 0.2.6. WSMac renamed files and
  programs (P0) and split `wsmd.cpp` into a route table (P1), so each one needs a port. Offer them
  as a design and a reference implementation, or port them first.
- The fixes that only touch WSMac features are not offered: instance import and export
  (P3-P8a H1, M1, L4, L5), the guest proxy (A2-7 M1) and the release scripts (P3-P8a L1-L3, L6;
  A2-7 L1-L4). WSM 0.2.6 has none of these features.

## Checks done

- Each `wsm-0.2.6/` patch: `git apply --check` on `92e4b99` passes. All five together with
  `git am` pass, in any order (they do not depend on each other). Result: 3 files changed,
  283 insertions, 13 deletions.
- Each `reference/` patch: `git apply --check` on `92e4b99` fails, as expected (see above).
- WSM 0.2.6 still has every issue below (checked in `92e4b99`'s source; file and line in the table).
- **Not done:** none of the patches was compiled or tested against WSM (no builds in this task).
  The WSMac originals were built and tested in WSMac (P1 report; T1 30/30 CTest and the T2 checks
  listed there). Before an offer, build WSM with the patches applied and repeat the checks named
  in each rationale.
- The patches' `From:` line is the owner's git identity. Change it with `git am` then
  `git commit --amend --reset-author`, or edit the header, if another identity should post.
- Secret scan of this folder: no keys, tokens or passwords (pattern search for private-key
  blocks, GitHub/AWS/Slack tokens and `WSMACDPAPI1` blobs).

## Offers, in priority order

### Ready for WSM 0.2.6 (`wsm-0.2.6/`)

| # | Patch | WSM issue | Severity (WSM analysis) | WSMac origin |
| --- | --- | --- | --- | --- |
| 1 | [0001-wsmd-refuse-the-guest-foreign-Host-headers-and-forei.patch](wsm-0.2.6/0001-wsmd-refuse-the-guest-foreign-Host-headers-and-forei.patch) | Unauthenticated API with `Access-Control-Allow-Origin: *`; reachable by web pages (CSRF, DNS rebinding) and by the guest (`wsmd.cpp:179-181`, accept loop) | TD-01, high | `73bfbb0`, `1cc62c9`, `936adba`, `a7c0c4b` (reduced) |
| 2 | [0002-wsmd-never-throw-from-url_decode-on-an-invalid-escap.patch](wsm-0.2.6/0002-wsmd-never-throw-from-url_decode-on-an-invalid-escap.patch) | `GET /api/apps/icon?id=%zz` throws from `std::stoi` and ends wsmd (`wsmd.cpp:188-191`) | TD-02, high | `901ea1e` |
| 3 | [0003-webdav-never-serve-WSM-s-own-folders-or-Windows-auto.patch](wsm-0.2.6/0003-webdav-never-serve-WSM-s-own-folders-or-Windows-auto.patch) | The share serves every drive read-write, including WSM's guest password and SSH key, its own binaries and the Startup folders (`webdav_server.cpp` `drives()`, `map_path`) | TD-06, high (part) | `1cc62c9`, `635b2e4` (reduced) |
| 4 | [0004-webdav-refuse-device-names-and-names-Win32-would-cha.patch](wsm-0.2.6/0004-webdav-refuse-device-names-and-names-Win32-would-cha.patch) | Device names (`COM1`, `nul.txt`) and names with trailing dots or spaces pass `map_path` (`webdav_server.cpp:213-214`) | TD-22, med (part) | `635b2e4` |
| 5 | [0005-webdav-write-PUT-to-a-temporary-file-and-rename-it-o.patch](wsm-0.2.6/0005-webdav-write-PUT-to-a-temporary-file-and-rename-it-o.patch) | PUT truncates the target before the body arrives; a cut-off upload destroys the file (`webdav_server.cpp:535-552`) | TD-22, med (part) | `2319d93` |

**1. API: refuse the guest, foreign Host headers and foreign origins.** WSM's API has no access
check. A web page can send a `text/plain` POST without a CORS preflight, and with
`Access-Control-Allow-Origin: *` it can read every answer, including `/api/share` (the WebDAV
token) and `/api/vm/cmdline`. DNS rebinding skips CORS entirely. The guest reaches the API at
10.0.2.2. The patch refuses, before any route runs: a connection whose client socket belongs to a
`qemu-system` process (fail closed), a Host other than `127.0.0.1`/`localhost` (optionally
`:17421`), and an Origin other than `http://127.0.0.1:17421`; it drops the `Access-Control-Allow-*`
headers. WSM's own clients keep working: WsmManager and wsmlaunch send `Host: 127.0.0.1`, and the
Manager's pages are same-origin. It does **not** stop another local process; WSMac's bearer token
(reference R1) does, and is the complete fix. Check after a build: the Manager library and setup
work; `curl -H "Origin: https://example.com" -X POST http://127.0.0.1:17421/api/vm/start` gives
403; `curl -H "Host: evil.example" ...` gives 403; from macOS, `curl http://10.0.2.2:17421/api/health`
gives 403.

**2. url_decode never throws.** One request with an invalid escape terminates wsmd, and with it
the streamer and the QEMU supervision. The request loop has no exception handler. The patch
decodes only two valid hex digits and keeps any other `%`. Check: `curl
"http://127.0.0.1:17421/api/apps/icon?id=%zz"` answers (404) and wsmd keeps running. WSMac also
catches exceptions per request (its route table); WSM's single `if` chain would need a larger
change for that.

**3. WebDAV: never serve WSM's own folders or the autostart folders.** Through the share, a
program in macOS can read `runtime\config\guest\password` and the guest SSH key, change
`%LOCALAPPDATA%\WSM\root.txt`, or replace `bin\wsmd.exe` or drop a file into the Startup folder,
which Windows then runs. The patch refuses any request whose target resolves (through junctions,
symlinks and 8.3 names, by `GetFinalPathNameByHandleW`) into the WSM root, its runtime and storage
folders, the binaries and UI, `%LOCALAPPDATA%\WSM`, both Startup folders, both Start-menu Programs
folders, or the PowerShell profile folders. DELETE, MOVE, COPY and a replaced destination are
also refused when such a folder lies below the target; a COPY source may hold no reparse point.
Side effect: anything under the WSM root (also `fs\` and `runtime\shared\`) is no longer
reachable through this share. Check: from macOS, `cat ~/Windows/<drive>/<WSM root>/runtime/config/guest/password`
fails; writing into `~/Windows/C/Users/<user>/AppData/Roaming/Microsoft/Windows/Start Menu/Programs/Startup`
fails; ordinary folders still work. The complete fix is WSMac's share model (reference R2): one
dedicated folder by default and whole drives only when the user adds them.

**4. WebDAV: refuse device names and names Win32 would change.** A PUT to `.../COM1` writes to
the host's serial port, and a GET of a device can block the connection. A name with trailing dots
or spaces reaches a different file than the one named. Such names now get 404. Check: from macOS,
`echo x > ~/Windows/C/Users/<user>/nul.txt` fails and no device is touched; normal names work.

**5. WebDAV: PUT through a temporary file.** An upload that is cut off (network drop, sleeping
guest, cancelled Finder copy) leaves the user's file truncated. The patch writes
`<name>.wsm-put-<hex>.tmp`, renames it over the target only when the body is complete
(`MoveFileExW`, write-through), deletes it on failure, and hides such names in listings. Check:
cancel a large copy from Finder into an existing file; the old file is unchanged and no `.tmp`
file is left.

### Reference implementations (`reference/`, need a port)

| # | Patch | WSM issue | WSMac commits |
| --- | --- | --- | --- |
| R1 | [R1-api-bearer-token.patch](reference/R1-api-bearer-token.patch) | TD-01 complete fix: per-install bearer token kept with DPAPI and injected into the Manager's WebView; JSON-only POST; route table with per-request exception handling, timeouts and a busy lane; clients check who listens on the port before sending the token | `901ea1e`, `66da13c` (needs vendored nlohmann/json 3.12.0, not included), `9a5c8d8`, `fbd5ff7`, `73bfbb0`, `1cc62c9`, `936adba`, `a7c0c4b` |
| R2 | [R2-share-allowlist-and-verified-handles.patch](reference/R2-share-allowlist-and-verified-handles.patch) | TD-06 and TD-22 complete fix: one shared folder by default, whole drives only by choice, read-only where macOS could change programs; WebDAV I/O on the handle that was checked (no junction swap after the check); AppleDouble memory capped at 64 MiB (WSM keeps up to 20000 x 1 MiB in RAM) | `b135a68`, `2319d93`, `635b2e4`, `0b540c5`, `2eb9b40`, `7dc2373` |
| R3 | [R3-dpapi-guest-password.patch](reference/R3-dpapi-guest-password.patch) | TD-10: the macOS password is plain text in `runtime\config\guest\password` (`provisioner.cpp:903`) and in the setup payload | `8777fbc`, `b8cac04`, `0d7277b` (needs `secret_file.hpp` from `9a5c8d8`, in R1) |
| R4 | [R4-guest-host-key-pin.patch](reference/R4-guest-host-key-pin.patch) | TD-12: every ssh call uses `StrictHostKeyChecking=no` and `UserKnownHostsFile=NUL` (`provisioner.cpp:1062-1082`) | `2d7d34c`, `5f18494` |
| R5 | [R5-vnc-unix-socket.patch](reference/R5-vnc-unix-socket.patch) | TD-13 and TD-20: QEMU VNC on `127.0.0.1:5915` without a password (`window_streamer.hpp:86-87`, `provisioner.cpp:1184`); any local process can see and drive macOS. WSMac moves VNC to a unix socket in a short per-user folder | `e006fa8` |
| R6 | [R6-updater-checks.patch](reference/R6-updater-checks.patch) | TD-21 and TD-38: the release tag is scraped from JSON by substring (`updater.cpp:274`) and used in a command line and a file name; the installer is not verified before it runs | `64b81a1`, `170893b` |
| R7 | [R7-fixed-tool-paths.patch](reference/R7-fixed-tool-paths.patch) | TD-33: `find_ssh_tool` falls back to every `PATH` entry (`ssh_tools.hpp:24`), so a planted `ssh.exe` can run | `303ba7c` |
| R8 | [R8-clipboard-privacy.patch](reference/R8-clipboard-privacy.patch) | TD-35: every Windows text copy, password-manager entries included, goes to the macOS clipboard (`services.cpp:70`); no `ExcludeClipboardContentFromMonitorProcessing` check | `a117312` |
| R9 | [R9-safe-icon-paths.patch](reference/R9-safe-icon-paths.patch) | The guest-reported bundle id goes into icon and app file paths; WSM checks it only for the system-icon path (`wsmd.cpp:1212-1214`) | `d309158` |
