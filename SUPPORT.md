# Getting help

Check [docs/limitations.md](docs/limitations.md) for known limits and their
workarounds, and the Troubleshooting section of [README.md](README.md).
Then search [existing issues](https://github.com/xzZero/Quince/issues). Add details
to a matching report instead of opening duplicates. Use the setup, runtime/app
or feature-request form that fits the problem. Report security vulnerabilities
through the private channel in [SECURITY.md](SECURITY.md).

## Diagnostics to include

Quince targets Ubuntu 24.04 with KVM. Please include:

- The archive from `quince --export-diagnostics` (written to `~/Downloads`, or to
  a folder you name). It holds the logs and setup state, without tokens, keys or passwords.
- The output of `quince check`, which names missing packages, permissions and host problems.
- Quince version or commit, and the stage/percentage and elapsed time for setup problems.
- `uname -r` and `ls -l /dev/kvm`.
- `journalctl --user -u quinced` output covering the failure.
- Any setup log or screen capture from the Quince data directory, when present.
- Exact reproduction steps, expected and actual behavior.

Review files before uploading. Do not post passwords, tokens, private SSH keys,
Apple Account information, full runtime disks or unrelated personal files.
Redaction is not a guarantee that every sensitive detail is removed.

Quince is in active development: reports need time to reproduce, and support or
compatibility cannot be guaranteed for every system or application.
