# Pin liveness check (Q-2), 2026-12-10

Task Q-2 of the post-alpha plan (L-806, L-808). Every pinned download URL that a local or runner
release build fetches was checked from the host on 2026-12-10 (UTC late 2026-12-09) with HTTP
HEAD or a full GET. Files under 20 MB were downloaded and their SHA-256 compared with the pin.
Larger files were checked for HTTP 200 and Content-Length only, except the GitHub archives of
`packaging/make-source-bundle.ps1`: all of those were downloaded and hashed (L-806). Nothing that
was downloaded was run.

Sources: `origin/main` at c24d37e, and `origin/fix/l802-full-sources` for
`packaging/msys2-sources.lock` and the 9 archive pins in `make-source-bundle.ps1`
(`scripts/msys2-clang64.lock` is the same on both).

## Result

**All pins are online and every verified hash matches.** No pin needs refreshing; no re-pin is
needed before spending runner minutes.

| Group | Count | HTTP 200 | Hash verified | Not hashed (> 20 MB) | Failures |
|---|---|---|---|---|---|
| `scripts/msys2-clang64.lock` | 101 | 101 | 96 | 5 | 0 |
| `packaging/msys2-sources.lock` (l802) | 24 | 24 | 23 | 1 | 0 |
| GitHub archives, `make-source-bundle.ps1` (l802) | 9 | 9 | 9 | 0 | 0 |
| `release.yml`: WSM setup, Inno Setup | 2 | 2 | 1 (+1 local copy) | 1 | 0 |
| `scripts/fetch-webview2.ps1` (ci.yml, release.yml) | 1 | 1 | 1 | 0 | 0 |
| Rust 1.100.1 (`scripts/reims-pins.env`) | 5 | 5 | 2 | 3 | 0 |
| Actions pinned by commit | 3 | 3 (commit exists) | n/a | n/a | 0 |
| Runner artifacts (QEMU, reims) | 2 | not expired | yes | n/a | 0 |

## Risks

- **Unhashed large files.** Six MSYS2 files and the WSM setup over 20 MB were checked by
  size only. A server-side change would still fail the build's own SHA-256 check (it fails
  closed); it would not slip through. The WSM 0.2.6 setup bytes are also verified through the
  local copy `H:\WSMac-release\downloads\wsm-setup\WSM-Setup-0.2.6.exe` (SHA-256 equals the pin).
- **MSYS2 retention.** repo.msys2.org still serves every locked version today. MSYS2 removes
  superseded package files over time, so the lock can go stale without any change on our side
  (L-808). Re-run this check before every runner QEMU build; a 404 means refresh the lock, which
  is a re-pin.
- **GitHub archive regeneration (L-806).** All 9 archives hashed to their pins today. GitHub
  regenerates archives rarely but without notice; the bundle step fails closed on a change.
- **Runner artifacts expire.** Run 48134125829 expires 2027-03-08T18:46:05Z; run 48396306427
  expires 2027-03-09T20:19:23Z. Both are now kept on `H:` (below).
- **Rust.** The channel manifest for 1.100.1 is online and matches its published `.sha256`;
  rustup verifies each component against it. static.rust-lang.org has kept every stable
  release so far.

## Runner artifact backups (keep)

| Run | Artifact | Local copy | Check |
|---|---|---|---|
| 48134125829 (pinned QEMU) | `qemu-reims-b9d03e5ea13c40da89cf3070835a544d74c55877`, 133851914 bytes zipped, digest `sha256:cd3ece5b74e733d5d208cf06d85ea8ad3e68000049717ea53d227e85438f49c6`, expires 2027-03-08 | `H:\WSMac-artifacts\48134125829\` (666 MB) | `SHA256SUMS` (220 files) all match; the 164 file pins of `packaging/qemu-manifest.json` all match; `bin/qemu-system-x86_64.exe` after `llvm-strip --strip-debug` = `45e34d4ad50deb03a4da05768b1e64789b29627bb91d80f3ff1cc1e073bddb8c` (`stripped_sha256`). Byte-identical to the alpha.1 copy in `H:\WSMac-release\downloads\qemu-artifact\`. |
| 48396306427 (reims-ctl / reims-util) | `qemu-reims-2622559be463481a3bab16d7c495063a71b01b59`, 157882006 bytes zipped, digest `sha256:5dca766762110cc2984c67b5644e87e5f55e59488e9385b881ed4822d7036daa`, expires 2027-03-09 | `H:\WSMac-artifacts\48396306427\` (757 MB) | `SHA256SUMS` (222 files) all match. `bin/reims-ctl.exe` = `fdbc247d61b770e625ebdd438a41ba8ab6d4428e161ce92f89d0a803d94b5276`, `bin/reims-util.exe` = `6428f485e362fc7522b7f33def9e5aebf46263bc8713fea331a0a98a1acbb677`. |

`SHA256SUMS` itself: `ef239ac15bf2ce2e516c231a7a9bf83df4f51ca228dc239670ecf583b01b2445` (48134125829),
`4d213fce023b9f06c5008499e648ce83a564bf6fb5387f7fc79794ff1dbfcd53` (48396306427).

## Release inputs

| Pin | URL | Status | Hash verified |
|---|---|---|---|
| WSM 0.2.6 setup (`release.yml` `WSM_SETUP_SHA256` 73bf6480…) | https://github.com/mxhm11cr/WSM/releases/download/v0.2.6/WSM-Setup-0.2.6.exe | 302 then 200, 78228619 bytes | no (> 20 MB); local alpha.1 copy matches the pin |
| Inno Setup 6.7.1 (`INNO_SETUP_SHA256` 4d11e805…) | https://github.com/jrsoftware/issrc/releases/download/is-6_7_1/innosetup-6.7.1.exe | 200, 10619024 bytes | yes |
| WebView2 SDK 1.0.4370.26 (`fetch-webview2.ps1`, 1c0dacac…) | https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4370.26/microsoft.web.webview2.1.0.4370.26.nupkg | 200, 9829410 bytes | yes |
| `msys2/setup-msys2@3c51bf69…` (build-qemu-reims action) | https://github.com/msys2/setup-msys2/commit/3c51bf698df1e37b2261f53cb67797b97761185c | commit exists | n/a |
| `actions/checkout@11d5960a…` | https://github.com/actions/checkout/commit/11d5960a326750d5838078e36cf38b85af677262 | commit exists | n/a |
| `actions/upload-artifact@cf430e03…` | https://github.com/actions/upload-artifact/commit/cf430e030ddbb5b0abf93d22962f4752f3646cd9 | commit exists | n/a |

The build-qemu-reims action also installs `git curl diffutils make` through setup-msys2 without a
version pin; those are build tools outside the lock and were not checked.

## Rust toolchain 1.100.1

`rustup toolchain install 1.100.1 --profile minimal` on the Windows runner (host
`x86_64-pc-windows-msvc`) plus `rustup target add x86_64-pc-windows-gnullvm`. Release date
2026-11-27.

| Component | URL | Status | Hash verified |
|---|---|---|---|
| Channel manifest | https://static.rust-lang.org/dist/channel-rust-1.100.1.toml | 200 | yes: `5b7037ae…d273` equals the published `.sha256` |
| rustc (msvc) | https://static.rust-lang.org/dist/2026-11-27/rustc-1.100.1-x86_64-pc-windows-msvc.tar.xz | 200, 77822808 bytes | no (> 20 MB) |
| cargo (msvc) | https://static.rust-lang.org/dist/2026-11-27/cargo-1.100.1-x86_64-pc-windows-msvc.tar.xz | 200, 9830032 bytes | yes: equals the manifest's `xz_hash` |
| rust-std (msvc) | https://static.rust-lang.org/dist/2026-11-27/rust-std-1.100.1-x86_64-pc-windows-msvc.tar.xz | 200, 23408020 bytes | no (> 20 MB) |
| rust-std (gnullvm) | https://static.rust-lang.org/dist/2026-11-27/rust-std-1.100.1-x86_64-pc-windows-gnullvm.tar.xz | 200, 28786312 bytes | no (> 20 MB) |

## GitHub archives (`make-source-bundle.ps1`, l802 branch): all downloaded and hashed

| Pin | URL | Status | Hash verified |
|---|---|---|---|
| `steelbrain/qemu-reims-vgpu@4571bc5` | https://github.com/steelbrain/qemu-reims-vgpu/archive/4571bc5fecb039e8cfd6837e077810fbe074e11b.tar.gz | 200, 39567463 bytes | yes (SHA-256 matches) |
| `steelbrain/reims-vgpu@3731afd` | https://github.com/steelbrain/reims-vgpu/archive/3731afd9b13416a24f74ec27a90b3913aef2dcc0.tar.gz | 200, 17995679 bytes | yes (SHA-256 matches) |
| `steelbrain/metal2vulkan@0b0ac58` | https://github.com/steelbrain/metal2vulkan/archive/0b0ac58eb0f69ed3b37007fbdf3b135a46f90699.tar.gz | 200, 44963503 bytes | yes (SHA-256 matches) |
| `steelbrain/reims-util@7867384` | https://github.com/steelbrain/reims-util/archive/7867384c0ab703b4c6aae36cbbb1a35fcffc8321.tar.gz | 200, 118977 bytes | yes (SHA-256 matches) |
| `qemu/seabios@b52ca86` | https://github.com/qemu/seabios/archive/b52ca86e094d19b58e2304417787e96b940e39c6.tar.gz | 200, 617867 bytes | yes (SHA-256 matches) |
| `qemu/ipxe@4bd064d` | https://github.com/qemu/ipxe/archive/4bd064de239dab2426b31c9789a1f4d78087dc63.tar.gz | 200, 3894850 bytes | yes (SHA-256 matches) |
| `qemu/qboot@8ca302e` | https://github.com/qemu/qboot/archive/8ca302e86d685fa05b16e2b208888243da319941.tar.gz | 200, 32463 bytes | yes (SHA-256 matches) |
| `qemu/edk2@2970e56` | https://github.com/qemu/edk2/archive/2970e5699ba6267f3384ffab20f96647578aebc8.tar.gz | 200, 19520190 bytes | yes (SHA-256 matches) |
| `openssl/openssl@8cf17aa` | https://github.com/openssl/openssl/archive/8cf17aaeb4599f8af87fefd810b5b5fee90fe69e.tar.gz | 200, 53347187 bytes | yes (SHA-256 matches) |

## `packaging/msys2-sources.lock` (l802 branch)

| Pin | URL | Status | Hash verified |
|---|---|---|---|
| `mingw-w64-at-spi2-core-2.62.2-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-at-spi2-core-2.62.2-1.src.tar.zst | 200, 603776 bytes | yes (SHA-256 matches) |
| `mingw-w64-cairo-1.18.6-2.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-cairo-1.18.6-2.src.tar.zst | 200, 32721088 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-freetype-2.15.0-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-freetype-2.15.0-1.src.tar.zst | 200, 2720468 bytes | yes (SHA-256 matches) |
| `mingw-w64-fribidi-1.0.18-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-fribidi-1.0.18-1.src.tar.zst | 200, 1224214 bytes | yes (SHA-256 matches) |
| `mingw-w64-gdk-pixbuf2-2.44.8-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-gdk-pixbuf2-2.44.8-1.src.tar.zst | 200, 6041939 bytes | yes (SHA-256 matches) |
| `mingw-w64-gettext-1.0-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-gettext-1.0-1.src.tar.zst | 200, 10267655 bytes | yes (SHA-256 matches) |
| `mingw-w64-glib2-2.90.2-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-glib2-2.90.2-1.src.tar.zst | 200, 5884999 bytes | yes (SHA-256 matches) |
| `mingw-w64-gmp-6.3.0-2.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-gmp-6.3.0-2.src.tar.zst | 200, 2097066 bytes | yes (SHA-256 matches) |
| `mingw-w64-gnutls-3.8.14-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-gnutls-3.8.14-1.src.tar.zst | 200, 7379950 bytes | yes (SHA-256 matches) |
| `mingw-w64-graphite2-1.3.15-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-graphite2-1.3.15-1.src.tar.zst | 200, 13317053 bytes | yes (SHA-256 matches) |
| `mingw-w64-gtk3-3.24.52-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-gtk3-3.24.52-1.src.tar.zst | 200, 13583458 bytes | yes (SHA-256 matches) |
| `mingw-w64-jbigkit-2.2-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-jbigkit-2.2-1.src.tar.zst | 200, 444421 bytes | yes (SHA-256 matches) |
| `mingw-w64-libdatrie-0.2.14-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libdatrie-0.2.14-1.src.tar.zst | 200, 327473 bytes | yes (SHA-256 matches) |
| `mingw-w64-libiconv-1.19.1-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libiconv-1.19.1-1.src.tar.zst | 200, 5104269 bytes | yes (SHA-256 matches) |
| `mingw-w64-libidn2-2.3.8-5.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libidn2-2.3.8-5.src.tar.zst | 200, 2147264 bytes | yes (SHA-256 matches) |
| `mingw-w64-libtasn1-4.21.0-2.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libtasn1-4.21.0-2.src.tar.zst | 200, 1732412 bytes | yes (SHA-256 matches) |
| `mingw-w64-libthai-0.1.30-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libthai-0.1.30-1.src.tar.zst | 200, 438909 bytes | yes (SHA-256 matches) |
| `mingw-w64-libunistring-1.5-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libunistring-1.5-1.src.tar.zst | 200, 4869845 bytes | yes (SHA-256 matches) |
| `mingw-w64-libusb-1.0.30-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-libusb-1.0.30-1.src.tar.zst | 200, 656634 bytes | yes (SHA-256 matches) |
| `mingw-w64-lzo2-2.10-3.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-lzo2-2.10-3.src.tar.zst | 200, 599995 bytes | yes (SHA-256 matches) |
| `mingw-w64-nettle-4.0-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-nettle-4.0-1.src.tar.zst | 200, 2630115 bytes | yes (SHA-256 matches) |
| `mingw-w64-pango-1.59.0-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-pango-1.59.0-1.src.tar.zst | 200, 1937704 bytes | yes (SHA-256 matches) |
| `mingw-w64-xz-5.8.5-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-xz-5.8.5-1.src.tar.zst | 200, 1681546 bytes | yes (SHA-256 matches) |
| `mingw-w64-zstd-1.6.0-1.src.tar.zst` | https://repo.msys2.org/mingw/sources/mingw-w64-zstd-1.6.0-1.src.tar.zst | 200, 2530643 bytes | yes (SHA-256 matches) |

## `scripts/msys2-clang64.lock`

| Pin | URL | Status | Hash verified |
|---|---|---|---|
| `mingw-w64-clang-x86_64-adwaita-icon-theme-51.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-adwaita-icon-theme-51.0-1-any.pkg.tar.zst | 200, 1828190 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-adwaita-icon-theme-legacy-46.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-adwaita-icon-theme-legacy-46.2-1-any.pkg.tar.zst | 200, 2152510 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-atk-2.62.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-atk-2.62.2-1-any.pkg.tar.zst | 200, 417957 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-brotli-1.2.1-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-brotli-1.2.1-1-any.pkg.tar.zst | 200, 465146 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-bzip2-1.0.8-4-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-bzip2-1.0.8-4-any.pkg.tar.zst | 200, 100308 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-ca-certificates-20261123-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-ca-certificates-20261123-2-any.pkg.tar.zst | 200, 397179 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-cairo-1.18.6-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-cairo-1.18.6-2-any.pkg.tar.zst | 200, 890183 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-clang-libs-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-clang-libs-23.1.7-1-any.pkg.tar.zst | 200, 33079538 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-clang-x86_64-compiler-rt-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-compiler-rt-23.1.7-1-any.pkg.tar.zst | 200, 1334420 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-cppdap-1.65.r11.g6464cd7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-cppdap-1.65.r11.g6464cd7-1-any.pkg.tar.zst | 200, 499997 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-crt-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-crt-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst | 200, 5822906 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-curl-8.23.0-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-curl-8.23.0-3-any.pkg.tar.zst | 200, 1774753 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-egl-headers-1.5.r284.3ae2b7c-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-egl-headers-1.5.r284.3ae2b7c-1-any.pkg.tar.zst | 200, 17482 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-expat-2.11.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-expat-2.11.0-1-any.pkg.tar.zst | 200, 201452 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-fontconfig-2.18.4-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-fontconfig-2.18.4-1-any.pkg.tar.zst | 200, 310142 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-freetype-2.15.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-freetype-2.15.0-1-any.pkg.tar.zst | 200, 667970 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-fribidi-1.0.18-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-fribidi-1.0.18-1-any.pkg.tar.zst | 200, 87130 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gdk-pixbuf2-2.44.8-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gdk-pixbuf2-2.44.8-1-any.pkg.tar.zst | 200, 882616 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gettext-runtime-1.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gettext-runtime-1.0-1-any.pkg.tar.zst | 200, 424222 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-giflib-6.1.3-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-giflib-6.1.3-2-any.pkg.tar.zst | 200, 121708 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gles-headers-3.2.r1065.7fc154c-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gles-headers-3.2.r1065.7fc154c-1-any.pkg.tar.zst | 200, 52284 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gmp-6.3.0-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gmp-6.3.0-2-any.pkg.tar.zst | 200, 602611 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gnutls-3.8.14-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gnutls-3.8.14-1-any.pkg.tar.zst | 200, 2400092 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-graphite2-1.3.15-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-graphite2-1.3.15-1-any.pkg.tar.zst | 200, 142767 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gtk-update-icon-cache-3.24.52-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gtk-update-icon-cache-3.24.52-1-any.pkg.tar.zst | 200, 25875 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-harfbuzz-15.2.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-harfbuzz-15.2.0-1-any.pkg.tar.zst | 200, 2537680 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-headers-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-headers-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst | 200, 10028227 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-hicolor-icon-theme-0.18-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-hicolor-icon-theme-0.18-1-any.pkg.tar.zst | 200, 19966 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-jbigkit-2.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-jbigkit-2.2-1-any.pkg.tar.zst | 200, 124066 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-json-glib-1.10.8-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-json-glib-1.10.8-2-any.pkg.tar.zst | 200, 196522 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-jsoncpp-1.9.8-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-jsoncpp-1.9.8-1-any.pkg.tar.zst | 200, 175903 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-lerc-4.3.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-lerc-4.3.0-1-any.pkg.tar.zst | 200, 337249 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libarchive-3.8.11-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libarchive-3.8.11-3-any.pkg.tar.zst | 200, 2204540 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libb2-0.98.1-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libb2-0.98.1-3-any.pkg.tar.zst | 200, 27655 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libc++-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libc++-23.1.7-1-any.pkg.tar.zst | 200, 2972657 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libc++-runtime-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libc++-runtime-23.1.7-1-any.pkg.tar.zst | 200, 533309 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libdatrie-0.2.14-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libdatrie-0.2.14-1-any.pkg.tar.zst | 200, 79826 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libdeflate-1.27-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libdeflate-1.27-1-any.pkg.tar.zst | 200, 99541 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libepoxy-1.5.10-7-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libepoxy-1.5.10-7-any.pkg.tar.zst | 200, 877055 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libffi-3.8.3-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libffi-3.8.3-1-any.pkg.tar.zst | 200, 55253 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libiconv-1.19.1-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libiconv-1.19.1-1-any.pkg.tar.zst | 200, 737955 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libidn2-2.3.8-5-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libidn2-2.3.8-5-any.pkg.tar.zst | 200, 173030 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libjpeg-turbo-3.2.1-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libjpeg-turbo-3.2.1-1-any.pkg.tar.zst | 200, 760173 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libpng-1.6.59-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libpng-1.6.59-2-any.pkg.tar.zst | 200, 419494 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libpsl-0.23.3-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libpsl-0.23.3-1-any.pkg.tar.zst | 200, 108463 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-librsvg-2.63.4-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-librsvg-2.63.4-1-any.pkg.tar.zst | 200, 10086499 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libssh2-1.11.1-4-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libssh2-1.11.1-4-any.pkg.tar.zst | 200, 423017 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libsystre-1.0.2-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libsystre-1.0.2-3-any.pkg.tar.zst | 200, 9018 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libtasn1-4.21.0-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libtasn1-4.21.0-2-any.pkg.tar.zst | 200, 202881 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libthai-0.1.30-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libthai-0.1.30-1-any.pkg.tar.zst | 200, 213403 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libtiff-4.7.2-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libtiff-4.7.2-2-any.pkg.tar.zst | 200, 728789 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libtre-0.9.0-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libtre-0.9.0-2-any.pkg.tar.zst | 200, 81864 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libunistring-1.5-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libunistring-1.5-1-any.pkg.tar.zst | 200, 865047 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libunwind-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libunwind-23.1.7-1-any.pkg.tar.zst | 200, 77092 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libuv-1.53.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libuv-1.53.0-1-any.pkg.tar.zst | 200, 207684 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libwebp-1.6.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libwebp-1.6.0-1-any.pkg.tar.zst | 200, 604990 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libwinpthread-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libwinpthread-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst | 200, 40844 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libxml2-2.15.4-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libxml2-2.15.4-3-any.pkg.tar.zst | 200, 1014573 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-llvm-libs-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-llvm-libs-23.1.7-1-any.pkg.tar.zst | 200, 46522263 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-clang-x86_64-llvm-tools-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-llvm-tools-23.1.7-1-any.pkg.tar.zst | 200, 34701024 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-clang-x86_64-lz4-1.11.1-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-lz4-1.11.1-2-any.pkg.tar.zst | 200, 204794 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-lzo2-2.10-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-lzo2-2.10-3-any.pkg.tar.zst | 200, 121558 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-mpdecimal-4.0.1-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-mpdecimal-4.0.1-3-any.pkg.tar.zst | 200, 166819 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-ncurses-6.6-5-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-ncurses-6.6-5-any.pkg.tar.zst | 200, 1568150 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-nettle-4.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-nettle-4.0-1-any.pkg.tar.zst | 200, 581370 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-nghttp2-1.71.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-nghttp2-1.71.0-1-any.pkg.tar.zst | 200, 199064 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-nghttp3-1.19.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-nghttp3-1.19.0-1-any.pkg.tar.zst | 200, 135356 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-ngtcp2-1.26.0-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-ngtcp2-1.26.0-3-any.pkg.tar.zst | 200, 308135 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-openssl-4.1.1-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-openssl-4.1.1-2-any.pkg.tar.zst | 200, 12181640 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-p11-kit-0.26.6-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-p11-kit-0.26.6-1-any.pkg.tar.zst | 200, 686336 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-pango-1.59.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-pango-1.59.0-1-any.pkg.tar.zst | 200, 916540 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-pcre2-10.49-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-pcre2-10.49-2-any.pkg.tar.zst | 200, 1462398 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-python-packaging-26.4-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-python-packaging-26.4-1-any.pkg.tar.zst | 200, 283532 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-rhash-1.4.6-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-rhash-1.4.6-1-any.pkg.tar.zst | 200, 237097 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-shared-mime-info-2.5.1-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-shared-mime-info-2.5.1-2-any.pkg.tar.zst | 200, 786579 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-spirv-llvm-translator-23.1.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-spirv-llvm-translator-23.1.2-1-any.pkg.tar.zst | 200, 2354023 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-spirv-tools-3~1.4.363.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-spirv-tools-3~1.4.363.0-1-any.pkg.tar.zst | 200, 3322586 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-sqlite-3.54.1-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-sqlite-3.54.1-2-any.pkg.tar.zst | 200, 2918594 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-tcl-8.6.18-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-tcl-8.6.18-1-any.pkg.tar.zst | 200, 2740603 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-tk-8.6.18-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-tk-8.6.18-1-any.pkg.tar.zst | 200, 2108869 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-tzdata-2026f-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-tzdata-2026f-1-any.pkg.tar.zst | 200, 226504 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-vulkan-loader-1~1.4.363.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-vulkan-loader-1~1.4.363.0-1-any.pkg.tar.zst | 200, 229565 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-wineditline-2.208-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-wineditline-2.208-1-any.pkg.tar.zst | 200, 61748 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-winpthreads-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-winpthreads-14.0.0.r777.g38da246f8-2-any.pkg.tar.zst | 200, 51875 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-xz-5.8.5-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-xz-5.8.5-1-any.pkg.tar.zst | 200, 1146976 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-zlib-1.4-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-zlib-1.4-2-any.pkg.tar.zst | 200, 881628 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-clang-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-clang-23.1.7-1-any.pkg.tar.zst | 200, 50727223 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-clang-x86_64-cmake-4.5.1-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-cmake-4.5.1-2-any.pkg.tar.zst | 200, 20403958 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-glib2-2.90.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-glib2-2.90.2-1-any.pkg.tar.zst | 200, 5433371 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-gtk3-3.24.52-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-gtk3-3.24.52-1-any.pkg.tar.zst | 200, 11626612 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libslirp-4.9.8-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libslirp-4.9.8-1-any.pkg.tar.zst | 200, 158474 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libusb-1.0.30-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libusb-1.0.30-1-any.pkg.tar.zst | 200, 164645 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-libva-2.24.1-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-libva-2.24.1-1-any.pkg.tar.zst | 200, 248154 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-lld-23.1.7-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-lld-23.1.7-1-any.pkg.tar.zst | 200, 14769923 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-mesa-26.3.1-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-mesa-26.3.1-1-any.pkg.tar.zst | 200, 12120600 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-meson-1.12.1-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-meson-1.12.1-3-any.pkg.tar.zst | 200, 2540290 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-ninja-1.13.2-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-ninja-1.13.2-1-any.pkg.tar.zst | 200, 194994 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-pixman-0.46.4-3-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-pixman-0.46.4-3-any.pkg.tar.zst | 200, 351650 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-pkgconf-1~3.0.11-2-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-pkgconf-1~3.0.11-2-any.pkg.tar.zst | 200, 150832 bytes | yes (SHA-256 matches) |
| `mingw-w64-clang-x86_64-python-3.14.10-4-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-python-3.14.10-4-any.pkg.tar.zst | 200, 28099053 bytes | no (> 20 MB: exists, size only) |
| `mingw-w64-clang-x86_64-zstd-1.6.0-1-any.pkg.tar.zst` | https://repo.msys2.org/mingw/clang64/mingw-w64-clang-x86_64-zstd-1.6.0-1-any.pkg.tar.zst | 200, 523129 bytes | yes (SHA-256 matches) |
