# reims-ctl contract

What WSMac relies on when it runs `reims-ctl.exe` (TD-07). Source: `crates/reims-ctl/src` of reims-vgpu at `kReimsRev` (`3731afd9b13416a24f74ec27a90b3913aef2dcc0`, `src/wsm-runtime/include/wsm/reims_contract.hpp`). File and line references are to that revision. They were read from source on 2026-12-08 and not yet checked against a binary built from it (Task B1).

WSMac builds every command line in `src/wsm-runtime/src/reims_args.cpp`, except plain `<verb> <name>` calls. Every call goes through `run_reims` (`wsm/reims_runner.hpp`), which has a timeout and can be cancelled.

## General

- **Parser.** The parser is clap derive (`cli.rs:21-34`). Options take `--name value` or `--name=value`. Yes/no options accept `--x`, `--x true` or `--x false`.
- **No subcommand.** With no subcommand, reims-ctl opens its interactive TUI (`cli.rs:626`). WSMac always passes a verb.
- **Exit codes.** 0 means success. Any error prints `reims-ctl: <message>` to stderr and exits 1 (`main.rs:43-46`). A closed stdout pipe gives 141. A usage error gives clap's own code, normally 2.
- **Migration notes.** Before a command, `migrate::run` may write notes to stderr (`cli.rs:632-634`). WSMac does not parse stderr.

## Configuration and registry

- **Config directory.** `REIMS_CTL_CONFIG_DIR` when it is set, used exactly as given. Otherwise `$XDG_CONFIG_HOME/reims-ctl` when that path is absolute, else `%USERPROFILE%\.config\reims-ctl` (`paths.rs:35-66`).
  - WSMac sets `REIMS_CTL_CONFIG_DIR` to `<root>\runtime\config\reims-ctl` for new installs (`wsm/reims_registry.hpp`).
- **Data directory.** `REIMS_CTL_DATA_DIR` or `XDG_DATA_HOME` works the same way. A new VM's default folder is `<data>/vms/<name>` (`paths.rs:68-85`).
- **Registry.** The registry is `<config>/vms.toml`, an array of `[[vm]]` tables, each with `name` and `dir` (`vm.rs:1048-1103`).
  - A missing file means no VMs.
  - Each save writes `vms.toml.tmp` and renames it, with entries sorted by name.
  - `open` finds a VM by name and loads `<dir>/vm.toml`. Any folder is accepted (`vm.rs:5-6`, `1110-1116`).
- **No import verb.** reims-ctl has no import or register verb (`cli.rs:37-180`). Task L2 registers an imported VM by appending one `[[vm]]` table, and must keep these rules:
  - The name must be new. Duplicates are not detected, and the first match wins.
  - The name must equal the `name` key in that VM's `vm.toml`.
  - A Windows path must be a TOML literal string (`'X:\...'`).
  - After the append, `list --json` must show the VM.

## Verbs WSMac calls

| Verb | Syntax WSMac uses | Output WSMac reads |
| --- | --- | --- |
| `--version` | `reims-ctl --version` | One line, `reims-ctl 0.1.0` (clap: name and `CARGO_PKG_VERSION`). Compared with `kReimsCtlVersion` by `check_reims_version`. |
| `create` | `create_args`: `create <name> (--macos <slug> --offline \| --installer "<path>") --memory <n>M --cpus <n> --ssh-port <n> --network false --audio false` | Exit code. The text `a VM named <name> already exists` on a clash. `--macos` conflicts with `--installer`, and `--offline` needs `--macos` (`cli.rs:485-491`). |
| `start` | `start <name>` | Exit code. A VM that already runs is an error (`runtime.rs:898`). |
| `stop` | `stop <name> [--force]` | Exit code. A VM that is not running gives exit 0 (`runtime.rs:1047`). |
| `set` | `set <name> --cpus N`, `--memory <n>M`, `--ssh-port N`, `--env K=V`, `--network true`, `--disk-controller virtio\|ahci`, `--extra-args "<value>"` (`set_extra_args`), `--gpu <auto\|N>` (`set_gpu_args`) | Exit code. |
| `eject` | `eject <name>` | Exit code. x86-64 VMs only. |
| `delete` | `delete_args`: `delete <name> [--keep-files] --yes` | Exit code. **Without `--yes`, reims-ctl asks on stdin and exits 0 when nothing is deleted** (`cli.rs:1027-1102`). It refuses a running VM, and removes the folder only when that folder holds `vm.toml`. |
| `list --json` | `list --json` | A JSON array of `{"name", "dir", "state": "running"\|"stopped"\|"broken", "pid": int\|null}` (`cli.rs:816-866`). No VMs gives `[]`. |
| `gpus` | `gpus` | A first line of text, then one line per GPU: `"{:>2}. {name}  [{vendor:04x}:{device:04x}]{  icd}"` (`cli.rs:1471-1514`). The numbers start at 1. |

### Value forms

- **`--memory`.** A bare number means **GiB**. Units M, MB, MiB, G, GB, GiB, T, TB and TiB are accepted in any case (`vm.rs:867-888`). WSMac always adds `M`. Validation needs at least 2048 MiB and 1 to 256 CPUs (`vm.rs:675-681`).
- **`--extra-args`.** Replaces the VM's whole list. The value is split with POSIX shell quoting (`shlex`), and an empty string clears the list (`cli.rs:1418-1420`).
  - Because of the replacement, `extra_args_value` builds the full list in one place: WSMac's sockets (`wsmac_qemu_extra_args`), the install IO options and the payload stick.
- **`--env KEY=VALUE`.** Sets or replaces one key. `KEY=` removes it. Other keys stay (`cli.rs:1421-1430`).
- **`--gpu`.** `auto`, `default` or an empty value means automatic. A number is the 1-based index shown by `gpus`. A path to a `*.json` file is used as a Vulkan ICD. Any other text matches part of a GPU name, ignoring case, and must match exactly one GPU (`cli.rs:868-898`).

## vm.toml

reims-ctl writes `vm.toml` as `VmConfig` (`vm.rs:17-62`).

- **Required keys.** `name`, `profile`, `cpus`, `memory_mib` (in MiB) and `disk`.
- **Optional tables.** `[network]` (`ssh_port`), `[gpu]` (`select`, `name`), `[q35]` and `[extra_env]`.
- **No `macos` key.** `--macos` is used only to download the installer at create time. So WSMac cannot read an instance's macOS version from `vm.toml`; see Task V1.

WSMac reads `vm.toml` only through `read_vm_toml` (`wsm/vm_toml.hpp`).

## Version check

`wsmacd` runs `reims-ctl --version` once at startup (`RuntimeHost::check_reims_ctl`):

- **Missing** (no exe, or `--version` failed): `/api/setup/begin` answers 503 `WSMac's reims-ctl is missing or broken. Repair the WSMac installation.`
- **Mismatch**: a warning goes to `logs\runtime.log`, and `/api/health` shows `"reims_ctl":"mismatch"`. Nothing is refused.
- **Match**: `/api/health` shows `"reims_ctl":"ok"`.
