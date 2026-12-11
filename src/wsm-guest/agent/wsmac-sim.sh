#!/bin/sh
# wsmac-sim (P7): the iOS Simulator from the Windows command line, a thin layer over
# "xcrun simctl" for WSMac's x86_64 guest. Design: docs/superpowers/specs/2026-12-10-P7-simulator-design.md.
#
#   wsmac-sim check                           Xcode selected, the guest's CPU, installed iOS runtimes
#   wsmac-sim get-runtime [<build version>]   xcodebuild -downloadPlatform iOS, universal variant
#   wsmac-sim runtimes | devices | types      simctl list runtimes / available devices / device types
#   wsmac-sim create <name> <device type> [<runtime>]   prints the new device's UDID
#   wsmac-sim boot <device>                   boots, waits until it is ready, opens Simulator.app
#   wsmac-sim install <device> <path.app>
#   wsmac-sim launch <device> <bundle id> [<app argument>...]
#   wsmac-sim screenshot <device> <file.png>
#   wsmac-sim shutdown <device|all>
#   wsmac-sim delete <device>
#
# <device> is a name, a UDID or "booted", as simctl takes it. Arguments go to simctl as single
# words, never through a shell. Exit 2 usage, 3 a prerequisite is missing, otherwise the exit
# status of xcrun or xcodebuild. Runs as the runtime user (Simulator needs its GUI session).
# Unbuilt and untested in a guest (P7-S1 is its first T2).
set -u

usage() {
    echo "usage: wsmac-sim check | get-runtime [<build version>] | runtimes | devices | types" >&2
    echo "       wsmac-sim create <name> <device type> [<runtime>] | boot <device> | delete <device>" >&2
    echo "       wsmac-sim install <device> <path.app> | launch <device> <bundle id> [<argument>...]" >&2
    echo "       wsmac-sim screenshot <device> <file.png> | shutdown <device|all>" >&2
    exit 2
}
die() { printf 'wsmac-sim: %s\n' "$2" >&2; exit "$1"; }

# A word for simctl: not empty, and not an option (a leading "-" would change simctl's meaning).
word() { case $1 in ''|-*) die 2 "\"$1\" is not a valid $2." ;; esac; }

# Xcode, not only the Command Line Tools: simctl and the iOS platform come with Xcode.app.
need_xcode() {
    dev=$(xcode-select -p 2>/dev/null) || dev=
    case $dev in
        *.app/Contents/Developer) ;;
        *) die 3 "Xcode is not selected (xcode-select -p: ${dev:-none}). Install it first: wsmac --xcode-install <Xcode.xip> --accept-license" ;;
    esac
}

[ $# -ge 1 ] || usage
cmd=$1; shift
case $cmd in
    check)
        [ $# -eq 0 ] || usage
        need_xcode
        arch=$(uname -m)
        # The guest is x86_64; an iOS runtime runs here only in its universal variant (Apple:
        # "Downloading and installing additional Xcode components").
        [ "$arch" = x86_64 ] || die 3 "This guest is $arch; wsmac-sim expects WSMac's x86_64 guest."
        printf 'xcode=%s\narch=%s\n' "$dev" "$arch"
        xcodebuild -version 2>/dev/null | head -n 1
        exec xcrun simctl list runtimes ;;
    get-runtime)
        [ $# -le 1 ] || usage
        need_xcode
        # Explicit universal: the default already is on an Intel Mac, but a wrong guess would
        # fetch an arm64-only runtime that never boots here.
        if [ $# -eq 1 ]; then
            word "$1" "build version"
            exec xcodebuild -downloadPlatform iOS -architectureVariant universal -buildVersion "$1"
        fi
        exec xcodebuild -downloadPlatform iOS -architectureVariant universal ;;
    runtimes) [ $# -eq 0 ] || usage; need_xcode; exec xcrun simctl list runtimes ;;
    devices)  [ $# -eq 0 ] || usage; need_xcode; exec xcrun simctl list devices available ;;
    types)    [ $# -eq 0 ] || usage; need_xcode; exec xcrun simctl list devicetypes ;;
    create)
        [ $# -eq 2 ] || [ $# -eq 3 ] || usage
        word "$1" "device name"; word "$2" "device type"; [ $# -eq 2 ] || word "$3" "runtime"
        need_xcode
        exec xcrun simctl create "$@" ;;
    boot)
        [ $# -eq 1 ] || usage
        word "$1" "device"
        need_xcode
        # bootstatus -b boots the device unless it is booted already, then waits until it is ready.
        xcrun simctl bootstatus "$1" -b || exit $?
        # The window is what WSMac streams; WindowStreamer::tune_simulators runs wsm-sim-tune.sh.
        exec open -a Simulator ;;
    install)
        [ $# -eq 2 ] || usage
        word "$1" "device"
        case $2 in *.app|*.app/) ;; *) die 2 "\"$2\" is not an .app bundle." ;; esac
        [ -d "$2" ] || die 2 "$2 does not exist (build it for the Simulator first)."
        need_xcode
        exec xcrun simctl install "$1" "$2" ;;
    launch)
        [ $# -ge 2 ] || usage
        word "$1" "device"; word "$2" "bundle id"
        need_xcode
        exec xcrun simctl launch "$@" ;;
    screenshot)
        [ $# -eq 2 ] || usage
        word "$1" "device"; word "$2" "file name"
        need_xcode
        exec xcrun simctl io "$1" screenshot "$2" ;;
    shutdown|delete)
        [ $# -eq 1 ] || usage
        word "$1" "device"
        # "simctl delete all" and "delete unavailable" remove several devices and their data:
        # only one device at a time here.
        if [ "$cmd" = delete ]; then
            case $1 in all|unavailable) die 2 "delete takes one device, not \"$1\"." ;; esac
        fi
        need_xcode
        exec xcrun simctl "$cmd" "$1" ;;
    *) usage ;;
esac
