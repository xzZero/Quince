# Security policy

## Supported versions

| Version | Supported |
| ------- | --------- |
| 1.0.x   | Yes       |
| < 1.0   | No: update (0.3.x updates itself) |

Security fixes target the latest Quince release. Update before checking
whether an issue remains reproducible. Older versions do not have a separate
security maintenance branch. This policy does not imply a completed security
audit or guarantee that Quince or its bundled components are free of vulnerabilities.

## Report a vulnerability privately

Use [Report a vulnerability](https://github.com/xzZero/Quince/security/advisories/new)
in the Security tab of [xzZero/Quince](https://github.com/xzZero/Quince)
(GitHub private vulnerability reporting). Do not post exploit details or sensitive
information in public issues, pull requests or messages.

Include the affected Quince version, Linux distribution and kernel version, relevant configuration,
reproduction steps, expected security boundary, potential impact and a minimal
proof of concept where appropriate. Test only systems you own or have permission
to assess. Reports involving the daemon, local APIs, shared files, guest/host
integration, updates or packaged components are relevant.

Never upload passwords, access tokens, Apple Account credentials, private SSH
keys, full runtime disks or unrelated personal files. Review diagnostic reports
and screenshots before sharing; automatic redaction may not remove everything.

Ordinary setup failures, app compatibility problems and feature requests belong
in the public [issue forms](https://github.com/xzZero/Quince/issues/new/choose), with appropriate non-sensitive diagnostics. For an
upstream component vulnerability, identify the component so we can coordinate
with its maintainers rather than disclosing it publicly prematurely.

## Response and disclosure

We aim to acknowledge private reports within seven days. This is a best-effort
target, not a guaranteed service level or fix deadline. We will investigate,
communicate progress when possible and coordinate disclosure after assessing
the report. Please allow time for reproduction, a fix and verification.

## Release signing key

From 0.2.0 on, each release's `SHA256SUMS-<version>.txt` is signed by the maintainer with this OpenPGP key
(ed25519, created 2026-12-13, expires 2029-12-12):

```text
Quince releases <gbson96@gmail.com>
F3C6 D46E 8E93 50E0 5D8F  7C4C 6E48 0CC9 AD6F DAF8
```

The public key is [packaging/release-key.asc](packaging/release-key.asc). A release whose checksum file has no
`.asc`, or whose signature does not verify against this fingerprint, did not come from the Quince maintainer:
do not install it, and report it as above.

The key's expiry will be extended before 2029-12-12, and a release that carries the extended key published before
that date, so Quince's updater (which verifies against the key built into the installed copy) keeps working.
