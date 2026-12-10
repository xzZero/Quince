# WSM analysis 03: window streaming, input, guest integration, file sharing, apps, manager UI

Scope: window streamer, compositor, wire protocol, services, guest agent, WebDAV share, app registry/installer, USB passthrough, manager UI (app.js). Paths are relative to the WSM root (`H:/Coding/_untrusted/WSM`). Commit analysed: `4580bd1`. Everything is read-only static analysis; nothing was built or run. **(inferred)** marks conclusions not directly read in source.

## 0. Headline finding: the shipped path is agentless; the "guest agent + protocol" is dead code

The live design streams macOS windows with **no compiled code inside macOS**:

| Function | Real mechanism | Evidence |
|---|---|---|
| Window list, clipboard guest->host | One long-lived `ssh ... osascript -l JavaScript -` session running an embedded JXA script; line protocol on stdout | `src/wsm-runtime/include/wsm/window_streamer.hpp:2-8`, `src/wsm-runtime/src/window_streamer.cpp:76-143` (script), `:701` (spawn) |
| Pixels | QEMU **VNC** (RFB 3.8, raw encoding, loopback) when idle; **QMP `screendump`** (PPM) while the user is typing/clicking | `window_streamer.cpp:1125-1245` (VNC), `:1790-1827` (screendump), `:1285-1290` (choice) |
| Input | QMP `input-send-event` on a dedicated socket `wsm-in.sock` (QEMU usb-tablet absolute pointer + usb-kbd) | `window_streamer.cpp:1537-1588`; usb devices `src/wsm-core/src/vm_manager.cpp:86-88` |
| Commands / file copy / app launch | `ssh.exe` and `scp.exe` child processes as user `wsm` on 127.0.0.1:<ssh_port> with an ed25519-style key file | `window_streamer.cpp:251-255`, `:257-336` |
| Windows drives | Host WebDAV server, mounted in macOS with `mount_webdav` at `~/Windows` | `src/wsm-runtime/src/webdav_server.cpp`, `window_streamer.cpp:527-562` |

`wsmd.cpp:656-657` states it outright: "The old in-guest agent bridge isn't started ... nothing listens on the agent port". `GuestBridge` is constructed (`wsmd.cpp:575`) and used only as a fall-through sink for input events (`wsmd.cpp:593-613`), but `guest_bridge.start()` is never called (grep: only `stop()` at `wsmd.cpp:1645`), so `send_frame` always returns false (`guest_bridge.cpp:70`). `src/wsm-guest-agent/*` is only deployable through the legacy `/api/provision/deploy-agent` + `scripts/provision-guest.ps1:16-21` (hard-coded `F:\WSM\...`). `src/wsm-arm64/README.md` claims the agent routes arm64-only apps via rebar/maclator, but `wsm_guest_agent.m` contains only a comment about it (`:7`), no implementation.

Consequence for WSMac: the proto/agent files are a design sketch, not a working channel. The working "guest channel" is **SSH + the JXA watcher stdout + QMP + VNC**.

## 1. Architecture

### 1.1 Components

| Component | File | Responsibility |
|---|---|---|
| `WindowStreamer` | `src/wsm-runtime/src/window_streamer.cpp` (2028 lines), `include/wsm/window_streamer.hpp` | Window discovery, frame capture/crop/mask, input mapping+injection, focus, resize, menu bar, SSH helpers, clipboard, share mount, dropped files, app launch, setup-assistant auto-click, prewarm |
| `RootlessCompositor` | `src/wsm-compositor/src/compositor.cpp` (1093), `include/wsm/compositor.hpp`, `window_viewport.hpp` | One Win32 top-level window per Mac window; D3D11 + DXGI flip swap chain + DirectComposition visual per window; Win32 message handling; callbacks to streamer |
| `ClipboardBridge`, `WasapiAudioBridge`, `SharedFolderManager` | `src/wsm-services/src/services.cpp` | Windows text clipboard listener/setter; WASAPI writer (not fed by anything live); path-mapping policy helper (not used by WebDAV) |
| `WebDavServer` | `src/wsm-runtime/src/webdav_server.cpp` | Windows drives -> macOS |
| `AppRegistry`, `AppInstaller` | `app_registry.cpp`, `app_installer.cpp`, guest script `src/wsm-guest/agent/wsm-install.sh` | App library JSON, drag-drop install pipeline |
| `usb_passthrough.hpp` | `include/wsm/usb_passthrough.hpp` | Enumerate Apple/Bluetooth USB devices via QEMU's libusb; attach via QMP `device_add usb-host` in `wsmd.cpp` |
| `wsmd.cpp` HTTP API | `src/wsm-runtime/src/wsmd.cpp:940-1651` | Single-threaded loopback HTTP server on 127.0.0.1:17421; the manager UI and WebView host talk only to it |
| Manager UI | `src/wsm-manager/{index.html,app.js,styles.css}`, host `wsm_manager_launcher.cpp` | Library, settings, install, USB; WebView2 shell |
| `GuestBridge`, `protocol.hpp`, `wsm_guest_agent.m` | see section 4 | Legacy/unused TCP agent protocol |

Helper headers: `input_batches.hpp` (QMP event batching/pacing), `window_focus.hpp` (title-bar click point selection, coverage test), `window_pixels.hpp` (rounded-corner alpha), `guest_app_path.hpp` (allowlist for built-in app paths + shell quoting + base64), `reims_registry.hpp` (decides whether reims-ctl registry is per-install).

### 1.2 How a macOS window becomes a Windows window (end to end)

1. `WindowStreamer::start()` spawns 7 threads (`window_streamer.cpp:591-601`).
2. `watch_loop` waits for runtime-ready files and a `READY` desktop probe (`:654-697`), then starts `ssh ... "test $(stat -f %Su /dev/console) = wsm && exec osascript -l JavaScript -"` and writes the JXA script to its stdin (`:701-709`).
3. JXA loop polls `CGWindowListCopyWindowInfo(1|16)` (on-screen, no desktop elements) every 50 ms, filters layers/owners/sizes, resolves bundle ids via `NSRunningApplication`, and prints `W wid|pid|layer|x|y|w|h|owner|bundle;...` (back-to-front), `K` keepalive, `S w h` screen size, `A 0/1` Setup Assistant active, `C <base64>` clipboard (`:76-143`).
4. `watch_loop` parses lines (`:730-790`) and calls `apply_window_list` (`:898-1006`): diff vs `wins_`, 3-miss grace before removal (`:979-985`), stack-change signature, app-quit-on-last-window logic (`:935-973`).
5. New/changed windows -> `sync_host_window` (`:1008-1055`): host id = `kIdBase(1<<40) | wid`; position = guest points + per-pid offset (kept inside primary work area); style flags bit3 (popup, guest-drawn chrome) and bit6 (menu/transient) -> `compositor_.create_or_update_window()` (posts `WM_WSM_CREATE_OR_UPDATE` to the pump thread, `compositor.cpp:928-932`). A detached thread retries `set_window_identity` up to 20x50 ms to set AppUserModelID `WSM.App.<bundle>` and `.ico` (taskbar grouping with the Start-menu shortcut) (`window_streamer.cpp:1044-1055`, `compositor.cpp:1039-1070`).
6. Compositor creates the HWND (`compositor.cpp:743-800`): `WS_POPUP|WS_SYSMENU|WS_MINIMIZEBOX` + `WS_EX_NOREDIRECTIONBITMAP` + `WS_EX_APPWINDOW` for app windows (borderless, macOS draws its own title bar); menus get `WS_EX_TOOLWINDOW|TOPMOST|NOACTIVATE` (no taskbar). DWM corner rounding and border disabled (`:774-780`). `DragAcceptFiles`.
7. `capture_loop` (`:1249-1508`) produces pixels: VNC framebuffer (BGRX) or screendump (RGB), crops each window rectangle from the whole-screen frame (scaling by frame_px/screen_points), masks regions covered by other guest windows (using last known clean pixels or a histogram-guessed fill, `:1370-1440`), applies rounded-corner alpha (`:1452`, `window_pixels.hpp`), diffs rows against the previous frame, and calls `present_bgra_frame` with a dirty row band (`:1461-1463`).
8. `present_bgra_frame` (`compositor.cpp:939-986`): `ensure_swapchain` (flip-sequential, 2 buffers, premultiplied alpha, `CreateSwapChainForComposition`, bound to the HWND through `IDCompositionTarget`), `UpdateSubresource` into the back buffer, `Present1` with dirty rect or `Present`.
9. Windows owns z-order, focus, drag; the guest's z-order is used only for masking and for focus-raise clicks.

### 1.3 Window behaviours

| Behaviour | Implementation |
|---|---|
| Move | Native Windows move on empty title-bar pixels (`hit_caption` returns HTCAPTION, `window_streamer.cpp:1724-1788`); `WM_MOVE` -> `Move` action updates per-pid offset only, the guest window does not move (`:2000-2008`). Press goes to the app first; if `DragDetect` says drag, Windows moves (`compositor.cpp:500-540`). |
| Resize | Windows size loop on left/right/bottom bands (`compositor.cpp:471-499`, `WM_SIZING :599`); streamer replays it as a real mouse drag on the guest window edge (`on_resize_drag`, `window_streamer.cpp:1942-1987`). Windows window follows after the guest settles. |
| Fullscreen | F11 or Alt+Enter, or the green traffic light (reported as HTMAXBUTTON by pixel detection) -> host-only borderless monitor-sized window with letterboxing (`compositor.cpp:296-325`, `window_viewport.hpp`). The guest never enters macOS fullscreen (no Space created). Esc exits (`compositor.cpp:716-735`). |
| Minimize | Yellow light = Windows minimize (`compositor.cpp:501`). |
| Close | `WM_CLOSE` -> `Close` action -> guest: click title bar, then `meta_l`+`w` (`window_streamer.cpp:2010-2022`). Red light goes to the app. |
| Focus | `WM_SETFOCUS` -> `Focus` action -> `focus_guest_window` clicks a visible title-bar pixel in the guest to raise it (`:1067-1105`) or `open -b <bundle>` if fully covered. Focus loss releases all held keys/buttons (`on_focus_lost`, `:1681`). |
| Menu bar | The macOS menu bar is not mirrored. A synthetic window (`kMenuBarWid=0xFFFFFF01`) is cut from the guest's own menu bar (detected by pixel scan of the top rows, `:1329-1362`) and shown above the focused window only while the pointer hovers the strip above it (or at the top edge if no room) (`menubar_loop :1874-1940`). Menus opened from it are placed relative to it (`menubar_child`). |
| Off-screen windows | `fit_offscreen_windows` drags windows taller than the guest screen up inside the guest with synthetic mouse drags (`:1829-1872`). |
| Scale | `set_ui_scale` (1.0-3.0, setting "Mac app size"/auto from DPI, `wsmd.cpp:630-640`); runtime points x scale = Windows pixels. |
| Rounded corners / shadow | Alpha computed on CPU (`window_pixels.hpp`); radius 24 px (app) or 8 px (menu), scaled. |
| Quit semantics | Closing the last window of an app (only if the user initiated the close within 10 s) sends `kill -TERM <pid>` after 2.5 s (`window_streamer.cpp:935-973`). Finder is exempt. |

## 2. Dependencies

Host (Windows): MSVC/C++20; D3D11, DXGI 1.3, DirectComposition (`dcomp`), DWM, shell property store (`src/wsm-compositor/CMakeLists.txt`, `compositor.cpp:3-35`); Winsock (VNC socket, WebDAV, HTTP); Windows OpenSSH client `ssh.exe`/`scp.exe` (located by `ssh_tools.hpp`; missing => feature failure message); `tar.exe` (System32) to pack `.app` folders; 7-Zip at the fixed path `C:\Program Files\7-Zip\7z.exe` for the legacy import path (`app_registry.cpp:~265`); WebView2 runtime for `WsmManager.exe`; QEMU's `libusb-1.0.dll` and optionally UsbDk for USB (`usb_passthrough.hpp:239-266`); WASAPI (`services.cpp:181-233`).

QEMU / runtime flags needed (set elsewhere, sibling scope): `-vnc 127.0.0.1:15,display=gfx` (port 5915 = `kVncPort`, `window_streamer.hpp:85`), two extra QMP unix sockets `wsm-in.sock` and `wsm-cap.sock` (`runtime_host.cpp:230-234`, `provisioner.cpp:1112-1114`), usb-tablet + usb-kbd on `qemu-xhci` (`vm_manager.cpp:86-88`), SSH hostfwd, sshd with key auth and passwordless sudo for user `wsm` (`wsm-offline-setup.sh:51-56`).

GPU: the compositor uses only the host D3D11 device (hardware adapter, feature level 11.1/11.0, `compositor.cpp:148-170`) for presenting 2D bitmaps. The guest GPU (reims-vgpu / Metal) is a separate QEMU display device (README.md:56, `wsmd.cpp:279,333`) and its output is **read back as the framebuffer** via VNC/screendump; no IOSurface/shared-handle path exists. `WindowFrameHeader.pixel_format=2 (SharedNtHandle)` and `iosurface_id` in `protocol.hpp:104-109` are unimplemented. metal2vulkan and Vulkan are not referenced in this scope (**inferred:** they live inside the reims-vgpu/QEMU binaries). One side effect: wsmd keeps the QEMU display window alive but off-screen/click-through because hiding it stalls reims-vgpu's swapchain (`wsmd.cpp:279-282`).

Guest side (macOS): Foundation/AppKit/CoreGraphics via JXA (`ObjC.import`), `CGWindowListCopyWindowInfo` (bounds need no TCC grant, header comment), `NSWorkspace`, `NSPasteboard`, `NSRunningApplication`; zsh, `osascript`, `pbcopy`, `base64 -D`, `open`, `launchctl asuser`, `mount_webdav`, `sfltool`, `hdiutil`, `installer`, `ditto`, `xip`, `sips`, `codesign`, `lsregister`. Optional legacy agent uses CoreGraphics `CGWindowListCreateImage`, `CGEventPost` (needs Screen Recording + Accessibility TCC grants **(inferred)**).

## 3. Execution flows

### 3.1 Window enumeration (guest -> host)
JXA loop, 50 ms cadence (`window_streamer.cpp:141`, `delay(0.05)`). Skips owners in a deny list (Dock, SystemUIServer, Control Center, loginwindow...), alpha 0, layers <0, >=500, 20, 24, 25, sizes <24x16 or >2x screen (`:99-134`). Emits `W` only when the list changed or every 80th tick; else `K` (`:137-140`). Host stall watchdog `window_watcher_timed_out` (`runtime_desktop.hpp:30`) and `ServerAliveInterval=10` restart the session (`:716-720`, `:254`). Disconnect sentinel `"\x01"` drops all windows (`:68`, `:1000`).

### 3.2 Frame capture and transport
Two sources chosen per iteration (`:1285-1290`):
* **VNC** (default when no input in the last 900 ms and no stack change): thread `vnc_loop` does RFB 3.8, security None, shared flag, pixel format forced to 32bpp BGRX little-endian (`:1163`), encodings Raw + DesktopSize only (`:1165`), incremental requests re-issued after each update (`:1241`). Updates are memcpy'd into `fb_` under `fb_mu_` and the dirty bounding box accumulates (`:1195-1230`). Capture loop is woken by `cap_cv_` or a 100 ms timeout (`:1495`).
* **Screendump** while the user interacts (and as fallback): `dump_loop` runs `screendump` (PPM, `device=gfx`) over its own QMP session `wsm-cap.sock` to `%TEMP%\wsm_stream_frame.ppm`, reads it back, swaps it into `dump_px_`; the capture loop takes the newest. The next dump runs while the previous frame is cropped/presented (pipelining, `:1790-1827`). Without VNC, idle rate is ~6 fps (`budget=160 ms`, `:1499`); header says 5-10 fps screendump-only, ~28 fps (36 ms/round) when pipelined.
Everything is a whole-screen capture then CPU crop; windows are not captured individually, so overlap/occlusion is repaired by masking heuristics. Window bounds are guest points; frame density derived from `fw/screen_w` (`:1320`).

### 3.3 Host composition and Win32 window creation
See 1.2 steps 5-8. All HWNDs are created on the compositor pump thread; `present_bgra_frame` is called from the streamer capture thread under the compositor's recursive mutex using a multithread-protected D3D context (`compositor.cpp:165`, `:939-986`). Viewport: frame drawn at its own size x UI scale, top-left aligned, never stretched except in fullscreen (`:208-224`).

### 3.4 Input path
Windows message (UI/pump thread) -> `InputCallbacks` -> `WindowStreamer::on_*` -> JSON event string appended to `in_q_` -> `input_loop` thread -> QMP `input-send-event` on `wsm-in.sock`.

| Input | Details |
|---|---|
| Mouse move | `WM_MOUSEMOVE` mapped to window-local guest points (`compositor.cpp:~650`, `map_point`); `queue_abs` converts guest screen points to 0..32767 absolute axes (`window_streamer.cpp:1524-1535`). |
| Buttons | Left/right/middle only; `button>2` ignored (`:1601`). Press first runs `focus_guest_window` (may suppress the click, `:1611`). Left press in the top-left 90x44 px marks a user close (`:1610`). |
| Scroll | Only vertical `WM_MOUSEWHEEL`; delta accumulated (`wheel_remainder_`, `:1632`) and sent as discrete `btn wheel-up/down` notches; notches merged up to 12 per report (`input_batches.hpp:67-106`). No `WM_MOUSEHWHEEL`, no pixel/smooth scrolling. |
| Keyboard | `vk_to_qcode` (`window_streamer.cpp:145-190`): letters, digits, F1-F12, numpad digits, arrows, nav keys, OEM punctuation (US positions). **Windows Ctrl -> macOS Command (`meta_l/r`), Windows key -> Control**, Alt -> Option. Unmapped VKs are dropped (`:1691`). Auto-repeat key-downs dropped, macOS repeats itself (`:1692-1700`). |
| AltGr | The synthetic Left-Ctrl that precedes Right-Alt (same timestamp) is dropped so only Option reaches macOS (`compositor.cpp:696-707`). Correct only if the macOS layout's Option layer equals the user's AltGr layer **(inferred)**. |
| IME / text | None. No `WM_CHAR`/`WM_IME_*` handling anywhere in the compositor (grep). `InputText` (0x0124) is declared but never used. Input is physical-key replay, so layouts other than US-like mis-map punctuation **(inferred from `vk_to_qcode` OEM mapping)**. |
| Stuck-key protection | `held_keys_`/`held_buttons_` tracked; mismatches vs `GetAsyncKeyState` are released before the next event and on focus loss (`:1649-1686`). |
| Batching/pacing | `synchronized_input_batches` coalesces pointer moves (latest wins within a drain), merges wheel notches, emits one `input-send-event` per synchronous HID report (press and release never share a command) (`input_batches.hpp:62-106`). `InputCadence` enforces 10 ms between key events (20 ms for extended keys) and 3 ms for button transitions via a high-resolution waitable timer (`:32-61`, `window_streamer.cpp:1544-1558`). QMP ack timeout 3 s, two retries, nothing dropped (`:1569-1580`). |
| Latency probe | After a down event: `diag_wait_`, `cap_kick_` trigger an immediate capture; `/api/stream/latency` reports `dump_ms`, `input_to_frame_ms`, `cycle_ms` (`:1583`, `wsmd.cpp:1607`). |

Legacy agent path (unused): `inject_key_event` via `CGEventPost` using `mac_keycode` from `vk_to_mac_keycode` (`compositor.cpp:96-130`) where VK_CONTROL -> 0x3B (Control), unlike the streamer's Ctrl->Command policy; mouse x/y are used as global screen coordinates ignoring `window_id` (`wsm_guest_agent.m:127-146`).

### 3.5 Focus, hover, menu: see table 1.3. Hover moves go over VNC; click/key/scroll switch to screendump for 900 ms and moves within 2.5 s of a press are "urgent" (`:1590-1597`).

### 3.6 Clipboard sync (text only, both ways)

| Direction | Flow |
|---|---|
| Guest -> Windows | JXA loop watches `NSPasteboard.changeCount`; on change sends `C <base64 UTF-8>` for `public.utf8-plain-text`, length < 1,000,000 (`window_streamer.cpp:112-119`). `watch_loop` decodes it (`:765-775`), echo-suppresses via `last_clip_` (`clip_mu_`), then `on_guest_clipboard_` -> `ClipboardBridge::set_host_text` (`wsmd.cpp:654`, `services.cpp:126-143`; `suppress_next_` flag avoids the loop). |
| Windows -> guest | `ClipboardBridge` hidden message window with `AddClipboardFormatListener`, reads `CF_UNICODETEXT` on `WM_CLIPBOARDUPDATE` (`services.cpp:52-75`) -> `set_guest_clipboard` -> detached thread: `quick("printf %s '<b64>' | base64 -D | LANG=en_US.UTF-8 pbcopy")` (`window_streamer.cpp:380-390`). Dropped if >1,000,000 bytes or the watcher is not live. |
No images, RTF, HTML, files, or clipboard history. The `ClipboardOffer/Request` messages of `protocol.hpp:54-56` are unimplemented.

### 3.7 Drag and drop
Windows -> Mac only: `DragAcceptFiles`; `WM_DROPFILES` (max 64 paths) -> `on_files_dropped` (`compositor.cpp:427-439`) -> `open_dropped_files` (`window_streamer.cpp:491-525`). If the share is on and the path is `X:\...`, it maps to `$HOME/Windows/X/...` and opens in place; otherwise it `scp`s the file to `~/Downloads/WSM/<sanitized name>` (directories skipped). Then `open -R` (Finder) or `open -b <bundle>` or plain `open` through `quick`. Mac -> Windows drag is not implemented.

### 3.8 App install and launch
* **UI:** `app.js` `installFile()` -> `POST /api/apps/install` (body = Windows path, UTF-8) -> `AppInstaller::start()` single job at a time (`app_installer.cpp:151-169`). Drag and drop on the page: `postMessageWithAdditionalObjects("install", files)`; host reads `ICoreWebView2File::get_Path` and replies `{installPath}` (`wsm_manager_launcher.cpp:308-327`). Explorer handler and `/api/apps/add-builtin` (body = `/Applications/...app` validated by `is_guest_app_path`, `guest_app_path.hpp:7-24`) share the pipeline.
* **Pipeline** (`AppInstaller::run`, `app_installer.cpp:220-365`): ensure runtime running (`:233`), kick watcher, poll `ssh true` up to 120x2 s (`:236-239`), `mkdir` inbox, `scp` the guest script `wsm-install.sh` (`:244`), pack `.app` folders with `tar -cf` (`:264-272`) or hard-link/copy non-ASCII names to an ASCII staging name (`:277-289`), `scp` into `~/Library/Caches/WSM/inbox/<safe name>` (`:290`), run `zsh wsm-install.sh <file> <icondir>` via `guest_exec` with line callbacks (`STAGE`, `ERROR`, `APP id\tname\tver\tpath\ticon.png` on stdout/stderr lines, `:302-312`), `scp` icon PNG back and wrap to ICO (`png_to_ico`), `AppRegistry::upsert/save`, create Start-menu shortcut (sibling `shell_integration`), then `launch_app`.
* **Guest script** (`wsm-install.sh`): handles `.dmg` (`yes | hdiutil attach -nobrowse -readonly -noverify`, `:115`), `.pkg/.mpkg` (`sudo installer -pkg ... -target /`, `:80`), `.zip` (`ditto -x -k`), `.xip`, tar family, bare `.app`; copies to `/Applications` with `sudo ditto` (`:73`), strips quarantine/provenance xattrs (`:32-33,74`), `chmod`, **rejects Apple-silicon-only binaries** (`lipo -archs` must include x86_64, `:39-43`; this contradicts the arm64-translation story in `wsm-arm64/README.md`), ad-hoc re-signs broken signatures (`:47-49`), special Xcode first-launch handling (`:54-62`), `lsregister`, and builds icons with `sips` or an NSWorkspace JXA fallback with a 30 s watchdog (`:173-202`).
* **Legacy host-side import** (`POST /api/apps/import` -> `AppRegistry::register_app`, `app_registry.cpp:~245-330`): runs 7-Zip on a Windows archive, recursively unpacks nested containers up to depth 4, finds an `.app`, parses Info.plist XML with string search (binary plists fall back to scanning `Contents/MacOS`), reads Mach-O/fat headers for arch. Registry persisted as hand-formatted JSON in `runtime\config\apps.json` and re-read by a line-oriented parser (`:~175-215`); `icon_path` is not persisted.
* **Launch:** `POST /api/apps/launch` (`wsmd.cpp:1520-1558`): ensure runtime running, `streamer.kick()` after boot/resume, `launch_app(id)` -> `quick("sudo -n /bin/launchctl asuser $(id -u) /usr/bin/sudo -n -u $(id -un) /usr/bin/open -b <id>")` (`runtime_desktop.hpp:46-50`, `window_streamer.cpp:392-433`). Xcode adds `xcodebuild -runFirstLaunch` first and a 300 s timeout. If the immediate attempt fails it retries in a background thread every 3 s up to 60 times (`wsmd.cpp:1541-1545`). `pending_launches_` keeps the UI "launching" until a matching window appears. `prewarm_apps` cats the main binaries of the 3 most recent apps 15 s after the watcher goes live (`window_streamer.cpp:564-589`). Recent list in `runtime\config\recent-apps.txt` (`:421-433`).
* **Remove:** `/api/apps/remove` removes shortcuts, icons, registry entry, and for non-Apple bundles under `/Applications/` runs `pkill -f '<b>/Contents/MacOS/'; sudo rm -rf '<b>'` (`wsmd.cpp:1559-1580`), guarded against `'` and `..`.

### 3.9 Windows drives (WebDAV) and `~/Windows`
* Server: loopback only (`INADDR_LOOPBACK`), port 17422, `SO_EXCLUSIVEADDRUSE`, thread per connection (max 32, detached) (`webdav_server.cpp:~250-330`, `wsmd.cpp:678`).
* Guest URL: `http://10.0.2.2:17422/<32 hex token>/` (`webdav_server.hpp:154`); QEMU user networking exposes host loopback at 10.0.2.2 (`webdav_server.hpp:5-6`). Token generated once with `std::random_device`, stored plaintext in `runtime\config\share-token` (`wsmd.cpp:661-676`). Disabled by file `runtime\config\share-off` (all requests -> 403, `webdav_server.cpp:~385`).
* Mount: `mkdir -p ~/Windows; mount | grep -q " on $HOME/Windows " || /sbin/mount_webdav -S -v Windows '<url>' ~/Windows` (`window_streamer.cpp:540-541`), executed on `watching_` rising edge (`:759`) and on `set_share`. Then symlinks `~/Windows Desktop/Documents/Downloads` -> `~/Windows/<drive>/...known folders` via `SHGetKnownFolderPath`, Finder sidebar items via `sfltool`, and `NSNavLastRootDirectory` default to Windows Documents, once (`:543-560`). Layout: `~/Windows/C`, `~/Windows/D` ... (every FIXED/REMOVABLE drive, `webdav_server.cpp:~300 drives()`).
* Protocol: class 1+2 WebDAV: OPTIONS, PROPFIND (Depth 0/1, quota properties), GET/HEAD with Range, PUT (chunked or Content-Length, streamed to disk), DELETE (`remove_all`), MKCOL, MOVE/COPY (`fs::rename`/`fs::copy`), PROPPATCH (no-op), LOCK (fake token, creates empty file for new names), UNLOCK. AppleDouble `._*`, `.DS_Store`, `.Spotlight-V100`, etc. kept in an in-memory map (<=20000 entries, 1 MiB each) and never written to Windows (`:~160-175`, `:~345-380`). Windows system names (`$Recycle.Bin`, `System Volume Information`, pagefile...) hidden from listings.
* Path hardening: segments `.`/`..`, control chars and `\ : * ? " < > |` rejected (`map_path`), first segment must be a single letter (`:~215-235`).
* `/api/fs/open` mounts and `open ~/Windows` (`window_streamer.cpp:486-489`, `wsmd.cpp:1484-1497`).
* The legacy install helper `install-in-guest.sh` mounts an SMB share `//guest@10.0.2.2/qemu` at `/Volumes/WSM` and symlinks `~/WSM` (`:44-45`); no QEMU `smb=` option exists in the current command line (`vm_manager.cpp:90-95`), so this is dead **(inferred)**.

### 3.10 USB passthrough
`GET /api/usb/devices` loads QEMU's `libusb-1.0.dll`, lists devices with vendor 0x05ac (Apple) or Bluetooth class E0/01/01, never hubs (`usb_passthrough.hpp:239-282`; enumeration uses UsbDk backend option so bus/address match QEMU). `POST /api/usb/attach|detach` body `"<bus> <address> <product> [vendor]"` -> QMP `device_add driver=usb-host bus=xhci.0 id=wsmusb_<bus>_<addr>_<product> hostbus hostaddr vendorid productid` on the shared `qmp.sock`; fallback by vendor/product only when exactly one match; `device_del` to detach; state in function-local statics reset when `qemu.pid` changes (`wsmd.cpp:1051-1109`). Needs a WinUSB/UsbDk driver on the Windows side; the device is unavailable to Windows while attached. UI: `app.js:630-655`.

## 4. IPC and protocols

### 4.1 Live protocols

| Channel | Direction | Format | Where |
|---|---|---|---|
| JXA watcher stdout over SSH | guest -> host | Newline-delimited text. `S <w> <h>`, `A 0|1`, `W <entries ;-separated, fields |-separated>`, `K`, `C <base64>`. `\r` stripped. No escaping beyond replacing `|;` in owner names (`:134`). | `window_streamer.cpp:76-143`, parser `:730-790`, `apply_window_list :898` |
| SSH one-shot (`guest_exec`) | host -> guest | `ssh <opts> "<cmd>"`; stdout+stderr merged on one pipe; stdin closed; exit code = ssh exit code; timeout kills ssh; optional per-line callback | `:257-300` |
| SSH persistent shell (`quick`) | host -> guest | `exec /bin/zsh -s` kept open; each command is written as `<cmd> 2>&1; echo "__WSM_RC__ $?"`; response parsed until the marker; global mutex `sh_mu_` | `:338-377` |
| `scp` | both | `scp -q -i key -P port` to/from `wsm@127.0.0.1:<path relative to $HOME>` | `:302-331` |
| QMP (input) | host -> QEMU | JSON `{"execute":"input-send-event","arguments":{"events":[...]}}`; event items `{"type":"abs","data":{"axis":"x","value":0..32767}}`, `{"type":"btn","data":{"down":bool,"button":"left|right|middle|wheel-up|wheel-down"}}`, `{"type":"key","data":{"down":bool,"key":{"type":"qcode","data":"<qcode>"}}}`. Internal queue items are prefixed `M` (move), `E` (event), `W` (wheel) and stripped by the batcher. | `window_streamer.cpp:1510-1588`, `input_batches.hpp` |
| QMP (capture) | host -> QEMU | `screendump` filename=ppm path, `device:"gfx"` | `src/wsm-core/src/qmp_unix.cpp:196-205, 495-501` |
| VNC/RFB | QEMU -> host | RFB 3.8, auth None, raw rectangles + DesktopSize | `window_streamer.cpp:1125-1245` |
| HTTP API | UI/WebView/CLI -> wsmd | HTTP/1.1, `Connection: close`, plain-text or JSON bodies, 127.0.0.1:17421 | `wsmd.cpp:940-1651` |
| WebDAV | guest -> host | see 3.9 | `webdav_server.cpp` |
| WebView2 messages | page <-> `WsmManager.exe` | see 4.3 | `wsm_manager_launcher.cpp:236-332` |

There is no shared memory, no vsock, no virtio-serial and no GPU-side channel in this scope. Frames travel as RFB over loopback TCP or as PPM files on disk.

### 4.2 Legacy "WSM1" guest-agent protocol (`src/wsm-proto/include/wsm/protocol.hpp`, unused at runtime)
Transport: TCP. Agent **listens** on `0.0.0.0:4445` (`wsm_guest_agent.m:238-254`; port from argv, plist passes `4445`); host `GuestBridge` **connects out** to `127.0.0.1:4445` through QEMU `hostfwd=tcp:127.0.0.1:4445-:4445` (`guest_bridge.cpp:93-108`, `vm_manager.cpp:92`). Agent header comment says it "connects to" the host: wrong. One client at a time, accept-loop serial.

Framing (packed, little-endian, no padding, `protocol.hpp:68-77`):

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 4 | `magic` | `0x57534D31`; on the wire little-endian bytes `31 4D 53 57` |
| 4 | 2 | `version` | must equal `1`; mismatch => connection dropped (`validate_header`, `:181-185`) |
| 6 | 2 | `channel` | `Control=1, Window=2, Clipboard=3, Audio=4, GpuControl=5, FileSync=6` |
| 8 | 2 | `type` | `MsgType` |
| 10 | 2 | `flags` | always 0 |
| 12 | 4 | `seq` | per-sender counter (host atomic, agent plain `g_seq`); never checked |
| 16 | 4 | `payload_size` | host limit 64 MiB; agent limit 65536 on receive (`wsm_guest_agent.m:284`) |
Total header 16 bytes. No `static_assert`s on struct sizes; the agent re-declares the structs by hand (`wsm_guest_agent.m:23-81`), a drift risk.

Payload structs (all packed):

| Struct | Layout (bytes) | Size |
|---|---|---|
| `WindowRect` | x,y,w,h int32 | 16 |
| `WindowDescriptor` | u64 window_id, u64 parent_window_id, u32 pid, u32 style_flags (bit0 resizable, 1 closable, 2 minimizable, 3 popup, 4 modal, 5 transparent; **the streamer also uses bit6 = menu, undocumented**), WindowRect, f32 scale_factor, u8 visible, u8 focused, u16 title_len, then `title_len` UTF-8 bytes | 48 + title |
| `WindowFrameHeader` | u64 window_id, u32 width,height,stride,pixel_format (0 BGRA8888, 1 RGBA8888, 2 SharedNtHandle), u32 dirty_x,y,w,h, u64 iosurface_id, u64 timestamp_us, then pixels | 56 + data |
| `InputKeyEvent` | u64 window_id, u32 vk_code, u32 mac_keycode, u32 modifiers (bit0 Shift, 1 Ctrl, 2 Alt, 3 Win/Cmd), u8 pressed, u8 repeat, u16 reserved | 24 |
| `InputMouseMoveEvent` | u64 window_id, i32 x, i32 y, u32 modifiers | 20 |
| `InputMouseButtonEvent` | u64 window_id, i32 x, i32 y, u8 button (0 L,1 R,2 M,3 X1,4 X2), u8 pressed, u16 clicks, u32 modifiers | 24 |
| `InputScrollEvent` | u64 window_id, i32 x, i32 y, f32 dx, f32 dy, u32 modifiers | 28 |
| `WindowActionEvent` | u64 window_id, u32 action (Move1 Resize2 Focus3 Minimize4 Maximize5 Restore6 Close7), i32 arg1..arg4 | 28 |
| `AudioPcmHeader` | u32 sample_rate(48000), u16 channels(2), u16 bits(32 float), u32 frame_count, u64 timestamp_us, then float PCM | 20 + data |

The streamer reuses these same structs as **in-process event types** between compositor and streamer (`compositor.hpp:27-47`), which is why the header is still live.

Message types: Control 0x0001-0x0004 Hello/HelloAck/Ping/Pong, 0x0010 LaunchApp (payload = UTF-8 path), 0x0011 LaunchAppReply, 0x0012 TerminateApp, 0x0013/14 ListApps(Reply), 0x0015 ProcessExited, 0x0016 GuestShutdown, 0x0017 GuestStats; Window guest->host 0x0100-0x0105 (Created, Destroyed, Updated, Frame, Icon, MenuUpdated); Window host->guest 0x0120-0x0125 (Key, MouseMove, MouseButton, Scroll, Text, WindowAction); Clipboard 0x0200-0x0202 (Offer, Data, Request); Audio 0x0300-0x0303 (Config, PcmOut, PcmIn, Volume); `Error 0xFFFF`.

Implemented subset: guest sends WindowUpdated(0x0102)+WindowFrame(0x0103) for every visible layer-0 window in every ~16 ms loop and ClipboardData(0x0201, raw UTF-8, channel 3) (`wsm_guest_agent.m:148-231, 259-273`); guest handles only InputKey(0x120), InputMouseButton(0x122), LaunchApp(0x10) (`:290-303`). Host handles WindowCreated/Updated, WindowDestroyed, WindowFrame (pixel_format 0 only), ClipboardData, AudioPcmOut (`guest_bridge.cpp:128-171`). Not implemented anywhere: Hello/auth/version negotiation, Ping/heartbeat, Destroy emission by the agent, mouse move/scroll/text/window actions in the agent, host->guest clipboard, icons, menus, GpuControl, FileSync, ProcessExited/exec/PTY.
Versioning: a single constant `WSM_PROTO_VERSION=1`, strict equality, no capability bits. Auth: none (no token, no TLS, no peer check; the agent binds INADDR_ANY).

### 4.3 WebView2 messages and manager <-> host
The manager page is served by wsmd (`GET /`, `/ui/app.js`, `/ui/styles.css`) and loaded by `WsmManager.exe` into WebView2 at `http://127.0.0.1:17421/` (or `/setup`, `#settings`) (`wsm_manager_launcher.cpp:236`). DevTools disabled (`:224`). Page-to-host messages (`window.chrome.webview.postMessage`, accepted only when `args.Source` is exactly `http://127.0.0.1:17421/` possibly with a `#` suffix, `:246-249`):

| Page -> host | Host -> page |
|---|---|
| `"runtime-password:capabilities"` | `{type:"runtimePassword",action:"capabilities",ok:true,message:""}` |
| `"runtime-password:get"` | `{type:"runtimePassword",action:"get",ok,password|message}` (plaintext SSH/user password to the page) |
| `"runtime-password:set:<pw>"` (ASCII 32-126) | `{type:"runtimePassword",action:"set",ok,message}` (`:284-304`) |
| `postMessageWithAdditionalObjects("install", files)` (drop) | `{installPath:"C:\\...\\file"}` once per file (`:308-327`). This branch does **not** check `trusted` (`:307-318`), so any page in the WebView can ask for the path of files it holds (drag data only). |
Everything else is plain `fetch` to the HTTP API (`app.js:53-60`).

HTTP endpoints used by `app.js` (all unauthenticated, `wsmd.cpp`): `GET /api/apps` (JSON array: id,name,version,min_macos,bundle_path,executable_path,arch,requires_arm64_translation), `GET /api/apps/icon?id=`, `POST /api/apps/{launch,remove,install,add-builtin}` (body = id or path, raw text), `GET /api/apps/install/status` (`job,running,done,ok,percent,stage,error,file,opens,apps[]`), `POST /api/dialog/pick-app` (native Windows file dialog), `GET /api/vm/status`, `POST /api/vm/{start,sleep,stop,compact}`, `GET /api/provision/status`, `GET /api/windows` (compositor window list, includes unescaped titles), `GET /api/system/storage`, `GET|POST /api/settings/{resources,ui-scale,idle-shutdown,auto-start}`, `GET /api/update/status`, `POST /api/update/{check,auto,install}`, `GET /api/usb/devices`, `POST /api/usb/{attach,detach}`, `POST /api/fs/open`, `GET|POST /api/share`, `POST /api/diagnostics/export`. Diagnostics: `/api/stream/{status,latency,windows,key,dump}`, `/api/compositor/test-window`. Polling: runtime 2.5 s, apps 10 s, install status 0.5-2 s (`app.js:744-746`, `:379`).

## 5. Threading model (host side)

| Thread | Owner | Role | Sync |
|---|---|---|---|
| wsmd main/HTTP | `wsmd.cpp:968-1640` | accept -> read -> route -> respond, **one request at a time**; holds `apps_mu` and `api_mutex` for the whole request | `apps_lock`, `api_mutex` |
| compositor pump | `compositor.cpp:857-905` | creates all HWNDs, runs WindowProc, executes posted create/destroy/rescale | `recursive_mutex mutex` |
| `watch_thread_` | `watch_loop` | SSH + JXA reader; applies window lists; spawns detached helpers (trim, prewarm, mount, cleanup, kill, set_window_identity, clipboard paste) | `mu_` |
| `capture_thread_` | `capture_loop` (ABOVE_NORMAL) | crop/mask/present; owns `prev/clean` buffers | `mu_`, `fb_mu_`, `dump_mu_`, `frame_mu_`, `cap_mu_` |
| `dump_thread_` | `dump_loop` (ABOVE_NORMAL) | screendump over QMP session | `dump_mu_/dump_cv_`, hand-off via seq counters (one frame ahead) |
| `vnc_thread_` | `vnc_loop` | RFB reader, writes `fb_`, wakes capture | `fb_mu_`, `vnc_write_mu_` |
| `input_thread_` | `input_loop` (ABOVE_NORMAL) | drains `in_q_`, paces, QMP ack | `in_mu_/in_cv_` (200 ms wake) |
| `menubar_thread_` | `menubar_loop` | 40 ms poll, cursor hover, bar window placement, 1 Hz `fit_offscreen_windows` | `mu_` |
| `setup_thread_` | `setup_assistant_loop` | while Setup Assistant is up: screendump on shared QMP, template-recognize screens, click | none shared except atomics |
| clipboard monitor | `ClipboardBridge` | hidden message window thread | atomics |
| WebDAV acceptor + N detached connection threads (<=32) | `webdav_server.cpp` | serve | `clients_`, `litter_mu` |
| Installer worker | `AppInstaller::run` | one job | `mu_`, `registry_mu_` |
| Many detached `std::thread`s | `window_streamer.cpp` (paste, mount, kill, drop, focus-open, prewarm, cleanup, identity) | fire and forget | capture `this` |

Frame pacing: event-driven (VNC update or input kick) with 100 ms heartbeat; screendump mode up to ~28 fps pipelined, ~6 fps idle. No vsync coupling; `Present(0, 0)`.

Deadlock history is documented in-code: asking the compositor for window rects under `mu_` deadlocked because the compositor lock is held while it moves windows and calls back (`window_streamer.cpp:1887-1892`).

Flags:
* `quick()` holds `sh_mu_` for the whole command, up to the caller's timeout (30 s launch, 300 s Xcode launch, 60 s rm). Every other `quick` caller (clipboard paste, mount, kill, drop-open) queues behind it (`:338-377`).
* **HTTP thread blocking:** `/api/apps/launch` calls `launch_app` synchronously (`wsmd.cpp:1538` -> `quick`, up to 30/300 s), freezing the whole API and the UI polling for that time.
* `in_q_` is an unbounded `std::deque<std::string>` (`window_streamer.hpp:265`, `queue_events :1510-1523`); mouse moves are coalesced only when drained. While QMP stalls (3 s x 3 attempts per batch) queued moves accumulate.
* `watch_proc_` (void* HANDLE) is written by the watcher thread and used by `kick()`/`stop()` without synchronisation (`window_streamer.cpp:~262-264` kick, `:603-606` stop); `vnc_sock_` likewise; `trim_report_` is written from a detached thread. Races are benign in practice but UB by the letter.
* Detached threads capturing `this` outlive `stop()` (`set_guest_clipboard`, `mount_share`, `open_dropped_files`): use-after-free at shutdown. wsmd normally ends with `ExitProcess`, which hides it.
* `present_bgra_frame` and WindowProc share a recursive mutex: a slow Present blocks input callbacks that need `map_point` on the pump thread **(inferred)**.

## 6. Performance notes

* **Copies per presented frame, screendump mode (worst case, per window):** QEMU writes a whole-screen PPM (~6 MB at 1080p; comment `:1283-1284`) to disk (%TEMP%), read back into `px`, swapped to `dump_px_`, swapped to `shot` (no copy), crop+RGB->BGRA swizzle into `o.px` (copy 1), masking writes, `clean[g.wid] = o.px` copy when settled (copy 2), `memcmp` row diff against `prev`, `UpdateSubresource` CPU->GPU of only the dirty band (copy 3, `compositor.cpp:961/979`), `frames_by_win_[wid].px = o.px` full copy under `frame_mu_` (copy 4, `window_streamer.cpp:1486-1488`), `last = std::move(o.px)`. VNC mode replaces disk I/O with a socket read + memcpy into `fb_` but still crops the same way.
* **Encoding:** none. Raw RFB and PPM. Loopback makes this tolerable; a 4K runtime screen would not be.
* **Latency sources:** input pacing (3-20 ms gaps), QMP JSON ack, QEMU's own VNC refresh slow-down when idle (the reason for the screendump fallback), USB HID poll intervals (comments in `input_batches.hpp:46-49`), screendump (~36 ms per round measured by the author, `window_streamer.hpp:116-118`), crop/mask (CPU, single thread), JXA window list 50 ms + `apply_window_list` grace of 3 lists (~150-300 ms) for removals, 60 ms bounds-settle wait while a window moves (`:1349`), 250 ms "settled" stack window (`:1270`). Author measurement: key->pixel median 68 ms (screendump) vs 106 ms (VNC-only) in Safari (`:1286-1287`).
* Whole-screen capture means cost scales with screen size, not window count; each window repeats mask/hist work.
* `fnv1a` and `GuestWin::last_hash` appear to be dead (only reset to 0) **(inferred)**.
* Wheel: merging up to 12 notches per HID report keeps scrolling responsive (`input_batches.hpp:72`).
* WebDAV: 1 MiB read chunks, whole directory listing built in memory as an XML string; `GET` does not use `TransmitFile`.

## 7. Technical debt and risks

| # | Sev | Where | Finding |
|---|---|---|---|
| 1 | **High** | `wsmd.cpp:170-182, 940-957, 1041-1651` | HTTP control API has no authentication, no Origin/Host check, and replies `Access-Control-Allow-Origin: *` on every response. Any web page in the user's browser (CSRF; simple POSTs need no preflight; DNS rebinding) can start/stop the VM, install an arbitrary Windows-path file into macOS (`/api/apps/install`), toggle USB passthrough, read the app list, inject keystrokes (`/api/stream/key`), etc. Because QEMU slirp exposes host loopback to the guest at 10.0.2.2 (`webdav_server.hpp:5`), a process inside macOS can reach it too **(inferred for port 17421)**. WSMac must not extend this API with an exec endpoint without a bearer token. |
| 2 | **High** | `webdav_server.cpp` `drives()`, `services.cpp:285` | The share exposes **read-write access to every fixed and removable drive including `C:\`** (including delete, move, create). Only protection: 128-bit URL token. Policy "never share C:\" exists in `SharedFolderManager` but that class is not consulted by WebDAV (`wsmd.cpp:571,936` only populate it). A compromised guest app or a guest process that reads the token can write to Windows startup folders. |
| 3 | Med | `window_streamer.cpp:540-541` | Token is embedded in the `mount_webdav` command line: visible in guest `ps`/`mount` output to any guest process, and stored plaintext in `runtime\config\share-token` (`wsmd.cpp:662-675`). No rotation. |
| 4 | Med | `webdav_server.cpp` PUT | Truncates the destination (`ios::trunc`) before reading the body; a dropped connection leaves a partially written Windows file (no temp+rename). `MOVE` across volumes fails (`fs::rename`). Locks are fake (no mutual exclusion). Reparse points/junctions are followed; reserved device names are not filtered. Litter store can hold 20000 x 1 MiB in RAM. Detached connection threads reference the server after `stop()`. |
| 5 | Med | `wsmd.cpp:1478-1483` | `/api/provision/deploy-agent` interpolates the raw request body as `-GuestUser "<body>"` into a `powershell -ExecutionPolicy Bypass -File` command line: argument injection into the script. |
| 6 | Med | `wsmd.cpp:1538`, `window_streamer.cpp:392-413` | Synchronous 30-300 s guest command on the single HTTP thread (see section 5). |
| 7 | Med | `window_streamer.cpp:935-973` | App closed by `kill -TERM` when its last window disappeared after a user-initiated close. Unsaved state can be lost for apps that do not handle SIGTERM gracefully; heuristics (10 s user-close window, 2.5 s grace) can misfire. |
| 8 | Med | `window_streamer.cpp:1329-1362, 1467-1482, 1724-1788`, `window_streamer.cpp:1610` | Core UX depends on pixel heuristics tuned to one macOS appearance: menu-bar detection by colour scan, traffic-light colour thresholds, title-bar "smooth pixels" test, fixed 90x44 close-button region, hard-coded default button centres (49,26)/(72,26), radius 24, shadow margins 28/44. Dark/light mode, accent colours, new macOS releases, or non-default scaling break them. |
| 9 | Med | `window_streamer.cpp:1829-1872, 1067-1105, 1942-1987` | Window management by synthetic mouse drags/clicks in the guest (fit off-screen, focus raise, resize). They share the single guest pointer with the user's input and are only gated by time/button heuristics (`last_input_ms_<1500`). |
| 10 | Med | `compositor.cpp`, `window_streamer.cpp:145-190` | Input fidelity gaps: no IME/`WM_CHAR`, no horizontal wheel, no smooth scroll, partial VK map (no F13+, media, App key), US-positional punctuation, AltGr only right on matching layouts, 3-button mouse only. Non-US typing and CJK input will not work correctly. |
| 11 | Med | `window_streamer.cpp:76-143, 1150-1160` | Guest pixels are read from the VM display, not from the guest: windows covered by other windows or off the guest screen lack real pixels (masked with stale data or guessed fill); a guest screen saver/lock or login window blanks every window. |
| 12 | Med | `window_streamer.cpp:76, 83` etc. | Hard-coded values: user `wsm` and `/Users/wsm/...` (`:83`, `:701`, `:253`), `127.0.0.1`, VNC port 5915, SSH options with `StrictHostKeyChecking=no` and null known_hosts (`:253`, loopback only so low exploitability), `C:\Windows\System32\tar.exe`, `C:\Program Files\7-Zip\7z.exe`, `F:\WSM\...` in `provision-guest.ps1`, `C:\` special cases, default screen 1920x1080 (`window_streamer.hpp:242`), `/System/Library/...` Finder path. |
| 13 | Low | `compositor.cpp:930-931` | `new CreateUpdatePayload` leaks if `PostMessageW` fails. `set_window_identity` calls `CoInitializeEx` per call without `CoUninitialize` (`:1046`). Windows are never explicitly hidden from `Alt+Tab` except menus. |
| 14 | Low | `services.cpp:139-141` | `suppress_next` is set before `SetClipboardData`; if it fails the next real user copy is swallowed. Clipboard bridge syncs **every** Windows text copy (including passwords from a password manager) into the guest pasteboard while the runtime is up, with no filter. `ClipboardBridge::set_host_text` is called from the watcher thread while the monitor thread owns the HWND. |
| 15 | Low | `services.cpp:325` | `resolve_safe_host_path` uses a raw prefix `compare` without a path-separator boundary (`C:\share` matches `C:\share-evil`) and `weakly_canonical` does not resolve existing symlinks against races. Currently unused. |
| 16 | Low | `app_registry.cpp:~175-215` | Hand-rolled JSON line parser: breaks on reformatting, drops `icon_path`, unescapes only `\n \r \t`, `"` and `\\` handling is partial. `register_app` blindly copies any dropped file to `fs\Applications` and extracts it with 7-Zip with a 120 s wait but ignores exit status of nested extractions. |
| 17 | Low | `app_installer.cpp:151-169` | `busy_` is claimed before the file is validated; `worker_.join()` on the HTTP thread. Install runs `sudo` as root in macOS on whatever the user dropped (by design; archives are trusted). `yes | hdiutil attach` auto-accepts EULAs. Build depends on `tar` packing; hard-link staging trick for non-ASCII names. |
| 18 | Low | `window_streamer.cpp:251-300` | Command lines are built with `quote_arg` that only escapes `"` (no trailing-backslash or `%` handling) and passed to `CreateProcessA` (ANSI): non-ASCII commands/paths break; app names are base64-wrapped as a workaround (`app_installer.cpp:255`). Guest command strings are assembled by concatenation in many places; escaping discipline relies on `guest_shell_quote` (`guest_app_path.hpp:25-28`) and `dq_home` (`window_streamer.cpp:466-476`). A newline inside a path would split the command in `quick()`'s line-based protocol **(inferred; Windows filenames cannot contain it)**. `quick()`'s marker `__WSM_RC__` can be spoofed by command output. A guest command that reads stdin would swallow following commands in `zsh -s`. |
| 19 | Low | `wsm_guest_agent.m` (if revived) | Unauthenticated listener on all guest interfaces (`:244`); `SIGPIPE` unhandled (send to closed socket kills the process, `:85-94`); `malloc` unchecked; non-matching magic leaves payload unread and desynchronises the stream (`:284`); full-window `CGWindowListCreateImage` of **all** windows every ~16 ms with no change detection or `WindowDestroyed` (`:148-231`); `CGWindowListCreateImage` is deprecated/unavailable on current macOS **(inferred)**; mouse coordinates are interpreted as global; titles via `strnlen(...,512)`; blocking `send` can starve input handling (single thread). Treat as a prototype. |
| 20 | Low | `README` vs code | Docs claim arm64 translation routing in the agent and `app_registry` flags `requires_arm64_translation`, but installer rejects non-x86_64 (`wsm-install.sh:40-43`) and no routing exists. |

## 8. WSMac extension points

| Need | Best existing channel | Already provided | Must be added |
|---|---|---|---|
| (a) Run CLI commands in the guest with stdin/stdout/exit code and PTY | **SSH** key auth as `wsm@127.0.0.1:<ssh_port>`. Reuse `ssh_base()` options (`window_streamer.cpp:251-255`), `ssh_private_key_path`, `runtime_ssh_port`, `ssh_tool_command`. | `guest_exec` (one-shot, exit code, merged stdout/stderr, line callback, timeout, no stdin) and `quick()` (persistent zsh, exit code via marker). Passwordless sudo, user `wsm`, key already provisioned. `ensure_running`+`kick` before use (`wsmd.cpp:1531-1536`). | PTY: launch `ssh -tt` (or `ssh.exe` with ConPTY) directly rather than via `guest_exec`; stdin forwarding; terminal resize and signal propagation; keep the runtime awake (`last_activity_ms_` is touched only by `guest_exec/quick/queue_events`, so an interactive session needs to refresh it or idle-shutdown will kill it, `wsmd.cpp:770-772`); separate stderr (`quick` merges); a `wsm` CLI front end (`wsm_cli.cpp` exists in sibling scope). Do **not** route interactive shells through `quick()` (global lock, no PTY). The legacy agent adds nothing here. |
| (b) Guest -> host notification of new listening ports (auto localhost forwarding) | **JXA watcher stdout** is the only always-on guest->host push channel (line protocol, parser at `window_streamer.cpp:730-790`). | Reconnect/keepalive/watchdog logic and a clean parser extension point (`C `/`W ` prefixes). | Add a `P <port,port,...>` line produced by the JXA loop at low cadence (e.g. via `NSTask` running `lsof -iTCP -sTCP:LISTEN -nP` **(inferred; not in repo)**) or a second SSH session polling `lsof`/`netstat`. Host side then opens forwards: simplest is `ssh -N -L 127.0.0.1:<p>:127.0.0.1:<p>` per port reusing `ssh_base()`, or QMP `human-monitor-command hostfwd_add` on the user-net **(inferred)**. QEMU only forwards ports declared in the command line today (`vm_manager.cpp:92-93`). |
| (c) Interop: guest launching Windows executables (`code.exe`) | Needs a guest->host request path. Candidates: (1) guest shim writes to a FIFO/socket read by the JXA watcher, which prints `X <b64 argv>` on its stdout (existing channel, authenticated by the SSH session); (2) guest calls host via 10.0.2.2 (reachable per `webdav_server.hpp:5`) to a new token-protected endpoint. | Host can already map a guest path to a Windows path in one direction: `guest_path_of_windows` (`window_streamer.cpp:455-464`, Windows -> `$HOME/Windows/<drive>/...`); the WebDAV share makes `~/Windows/C/...` the Windows file. | A reverse mapper (`~/Windows/X/...` -> `X:\...`), an allowlist and quoting policy, `CreateProcess` on the host, optional stdio proxying, and a guest shim (`code`, `explorer.exe`-style). Do not reuse wsmd's open HTTP API (finding 1). `GuestBridge`/proto has no exec message (`LaunchApp` is host->guest only). |
| (d) Clipboard for `pbcopy`/`pbpaste` | **Existing text clipboard sync** already makes `pbcopy` in the guest reach Windows (JXA `changeCount` -> `C` line, `window_streamer.cpp:112-119`) and Windows copies reach `pbpaste` (`quick ... pbcopy`, `:388`). | Both directions for UTF-8 text <= 1 MB with echo suppression, as long as the watcher session is live (needs a logged-in GUI session on the console, `:701`). | For Windows-side CLI (`pbcopy`-style from a Windows terminal into the guest, or `clip`): call `set_guest_clipboard`/`quick("pbpaste")` through a host entry point. Optional: images, RTF, binary-safe transfer, lower latency than 50 ms polling, sync without a GUI session (use `pbcopy` over SSH only works inside the user's Aqua session **(inferred)**). |
| (e) Windows drives as `/Volumes/C` | **WebDAV share** (`WebDavServer`) + `mount_webdav` from `mount_share()` (`window_streamer.cpp:527-562`). Server already serves each drive at `/<token>/C/`, so `mount_webdav ... 'http://10.0.2.2:17422/<token>/C/' /Volumes/C` should work with no server change **(inferred; PROPFIND on a drive root is handled with quota, `webdav_server.cpp:~420-440`)**. | Auth token, drive enumeration, enable/disable toggle (`share-off`), auto-mount on watcher start, Finder sidebar, known-folder symlinks. User `wsm` has passwordless sudo. | A mount per drive at `/Volumes/<letter>` (needs `sudo mkdir /Volumes/C && sudo chown wsm` before `mount_webdav`, or `sudo ln -s ~/Windows/C /Volumes/C` as a cheaper alias **(inferred)**), hot-plug of drives (server lists drives per PROPFIND, mounts are static), a read-only option, and the security fixes in findings 2-4 before widening exposure. |

Additional reusable pieces: QMP session infrastructure with two dedicated sockets (`QmpSession`, `qmp_unix.hpp:36-60`) for any new host->QEMU control; `AppInstaller` as a template for long guest jobs with `STAGE`/`ERROR`/`APP` line progress; `scp` helper for bulk file transfer (note it is slow and per-call SSH); guest staging dir `~/Library/Caches/WSM/` with a versioned `wsm-trim.sh` (`src/wsm-guest/agent/`) deployed by `copy_to_guest` on every watcher start (`window_streamer.cpp:747-751`), a natural place to ship a `wsm-cli` guest helper without compiling anything in macOS.

## 9. Open items not verified

* Whether QEMU's slirp restricts guest access to 127.0.0.1 services other than those forwarded; `10.0.2.2` reachability of port 17421 is assumed from the WebDAV design, not tested.
* Exact behaviour of JXA `osascript` over SSH with respect to TCC and pasteboard access on newer macOS; the code only works because the session is guarded by `stat -f %Su /dev/console = wsm`.
* `wsm_cli.cpp`, `shell_integration.cpp`, `runtime_host.cpp`, `provisioner.cpp`, `qmp_unix.cpp` were read only where they intersect this scope.
