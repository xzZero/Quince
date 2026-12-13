# Contributing to Quince

Thank you for helping improve Quince. It is still actively developed; preserving
working installations matters more than merging changes quickly.

## Before starting

Search existing [issues](https://github.com/xzZero/Quince/issues) and
[pull requests](https://github.com/xzZero/Quince/pulls), and check
[docs/limitations.md](docs/limitations.md) for known limits. Discuss substantial architecture, setup, runtime,
dependency or user-experience changes in an issue first. Keep each PR focused,
explain the trigger and resulting behavior, and identify its related issue.
Use the issue forms for bugs and requests; report vulnerabilities through
[SECURITY.md](SECURITY.md), not a public issue.

## Build and test

Quince builds on Ubuntu 24.04 (x86_64). Install the build tools the CI uses:

```bash
sudo apt install cmake ninja-build libwayland-dev libxkbcommon-dev wayland-protocols zlib1g-dev \
  libwebkitgtk-6.0-dev libadwaita-1-dev libgtk-4-dev openssh-client
```

Then build and run the tests:

```bash
cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure
```

Running macOS needs KVM (`/dev/kvm` and the `kvm` group); see the requirements in [README.md](README.md).

## Real Quince testing is required for behavioral changes

Changes affecting installation, runtime behavior, app windows, input, storage,
updates or device integration must be tested in a real Quince environment before
merging. A successful build or automated test run alone is not sufficient.

Untested contributions are welcome as **draft PRs**. Clearly state what remains
untested. They require validation by the contributor, a maintainer or a trusted
tester before acceptance. Do not claim that code was tested because it compiles
or because an automated assistant says it should work.

Provide:

- The tested commit, Quince/Linux versions and relevant hardware/storage details.
- Exact reproduction and verification steps, expected/actual results and failures.
- Commands and results for relevant automated tests, plus manual Quince evidence.
- For setup changes: a fresh setup or the affected retry/resume path, as relevant.
- For updates/storage changes: an upgrade with existing runtime/apps preserved,
  and checks that another installation is not stopped, replaced or deleted.
- For window/input changes: the affected app, click/key/scroll/resize sequence,
  dialogs and relevant display scaling. Test the actual reported interaction.
- For devices: the real device/driver and attach/detach behavior, when applicable.

Use an isolated test installation and preserve working data. Never erase a user's
runtime to make a test pass. Attach relevant logs/screenshots or concise results,
reviewed for sensitive information. Attach the archive from
`quince --export-diagnostics` and the output of `quince check`; setup reports
also benefit from `journalctl --user -u quinced` output and any installer screen
capture (ZIP it if necessary). Runtime/app reports should include `uname -r`,
`ls -l /dev/kvm` and the service journal.

Documentation-only changes do not need a full macOS setup. Explain that scope
and validate links, examples and rendering. Maintainers decide the appropriate
validation for each change; do not mark irrelevant tests as passed.

## Review and merging

Keep the PR mergeable with current `main`. Resolve conflicts and rerun affected
tests after changes to the tested code. New commits can invalidate an earlier
approval or its testing evidence. Maintainers review compatibility, scope,
diagnostics and regression risk, and may request changes or further testing.
Submission does not guarantee acceptance, even when checks pass.

The `Linux build and tests` CI check builds the native targets (Ubuntu 24.04,
`cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build`)
and runs selected tests that do not need a live macOS guest or desktop/GPU testing.
It is **not** proof that installation, rendering, input or a real device works.
Those workflows still need manual verification. There is no automatic merge
based solely on checked boxes or a green build.

## Licensing and attribution

Original Quince code is Apache-2.0 unless stated otherwise. Submit contributions
under the same terms for the original code you contribute; you retain your
copyright. Existing upstream code keeps its own license: Quince is a port of
WSMac, itself a fork of [WSM](https://github.com/mxhm11cr/WSM) by mxhm11cr and the
WSM contributors (see [NOTICE](NOTICE)).

For borrowed or adapted code, identify its source URL, version/commit, license,
copyright holder and modifications. Preserve notices and update
`THIRD_PARTY_NOTICES.md` and the license bundle where needed. Do not add code
you lack permission to contribute, secrets, runtime disks, credentials, generated
caches, proprietary app installers or unrelated files.

Please communicate respectfully. One useful report with evidence is more helpful
than duplicates or repeated demands for an immediate merge or release.
