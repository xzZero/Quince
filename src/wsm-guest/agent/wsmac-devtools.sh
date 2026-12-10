#!/bin/sh
# WSMac developer tools (P4 D1): the Xcode Command Line Tools and Homebrew. wsmacd runs this as
# the runtime user with "sh -s"; the variables below come first on stdin (devtools.hpp).
#
#   WSMAC_ACCEPT_LICENSE   must be "yes": installing the Command Line Tools accepts Apple's
#                          "Xcode and Apple SDKs Agreement" (wsmac --devtools --accept-license)
#   WSMAC_BREW_PKG_URL, WSMAC_BREW_PKG_SHA256, WSMAC_BREW_TEAM_ID
#                          the pinned, signed Homebrew installer (never the curl | bash script)
#   http_proxy, https_proxy, no_proxy (optional)   for curl and softwareupdate
#
# Output: "STAGE <text>" lines, "ERROR <text>" on failure, and on success a last line
# "DEVTOOLS clt=<version> brew=<version>". Exit 2 no consent, 3 Command Line Tools, 4 Homebrew
# download, hash or signature, 5 Homebrew install.
# git, clang and python3 are stubs until the tools exist; calling one opens a dialog in macOS and
# hangs, so this script never calls them (xcode-select -p shows no dialog).
# Host tests only: WSMAC_TEST_ROOT prefixes every absolute path, and WSMAC_SUDO replaces "sudo -n".
set -u
root=${WSMAC_TEST_ROOT-}
sudo=${WSMAC_SUDO-sudo -n}

stage() { printf 'STAGE %s\n' "$*"; }
die() { printf 'ERROR %s\n' "$2"; exit "$1"; }

[ "${WSMAC_ACCEPT_LICENSE-}" = yes ] || die 2 "Installing the developer tools needs --accept-license."

clt_git=$root/Library/Developer/CommandLineTools/usr/bin/git
if xcode-select -p >/dev/null 2>&1 && [ -x "$clt_git" ]; then
    stage "The Command Line Tools are installed."
else
    stage "Looking for the Command Line Tools in Software Update."
    # This marker makes softwareupdate list the Command Line Tools (as the CLT install dialog does).
    marker=$root/tmp/.com.apple.dt.CommandLineTools.installondemand.in-progress
    touch "$marker" || die 3 "Could not prepare the Command Line Tools install."
    label=$(softwareupdate -l 2>/dev/null | sed -n 's/^[* ]*Label: \(Command Line Tools for Xcode-[0-9.]*\)$/\1/p' | sort -V | tail -n 1)
    if [ -z "$label" ]; then rm -f "$marker"; die 3 "Software Update offers no Command Line Tools."; fi
    stage "Installing $label (this accepts Apple's Xcode and Apple SDKs Agreement)."
    $sudo softwareupdate -i "$label" >/dev/null 2>&1
    rc=$?
    rm -f "$marker"
    [ "$rc" = 0 ] || die 3 "softwareupdate could not install $label (exit $rc)."
    [ -x "$clt_git" ] || die 3 "The Command Line Tools are still missing after the install."
fi

brew=$root/usr/local/bin/brew
if [ -x "$brew" ]; then
    stage "Homebrew is installed."
else
    [ -n "${WSMAC_BREW_TEAM_ID-}" ] || die 4 "Homebrew's installer has no pinned signer; nothing was downloaded."
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-brew.XXXXXXXX") || die 4 "Could not make a temporary folder."
    trap 'rm -rf "$tmp"' EXIT
    pkg=$tmp/Homebrew.pkg
    stage "Downloading Homebrew."
    curl -fL --retry 3 -s -o "$pkg" "$WSMAC_BREW_PKG_URL" || die 4 "Downloading Homebrew failed."
    sum=$(shasum -a 256 "$pkg" | cut -d' ' -f1)
    [ "$sum" = "$WSMAC_BREW_PKG_SHA256" ] || die 4 "Homebrew's installer has the wrong SHA-256 ($sum)."
    # The leaf certificate ("1. ...") must carry the pinned team ID; pkgutil also checks the chain.
    signer=$(pkgutil --check-signature "$pkg" 2>&1 | sed -n 's/^ *1\. //p' | head -n 1)
    case $signer in
        *"($WSMAC_BREW_TEAM_ID)") ;;
        *) die 4 "Homebrew's installer is signed by \"$signer\", not by team $WSMAC_BREW_TEAM_ID." ;;
    esac
    stage "Installing Homebrew."
    $sudo installer -pkg "$pkg" -target / >/dev/null 2>&1 || die 5 "The Homebrew installer failed."
    [ -x "$brew" ] || die 5 "Homebrew is still missing after the install."
fi

# As the runtime user, never root: Homebrew refuses root and keeps the setting per user.
HOMEBREW_NO_ANALYTICS=1 "$brew" analytics off >/dev/null 2>&1 || stage "Could not turn Homebrew's analytics off."

clt=$(pkgutil --pkg-info com.apple.pkg.CLTools_Executables 2>/dev/null | sed -n 's/^version: //p')
version=$(HOMEBREW_NO_ANALYTICS=1 "$brew" --version 2>/dev/null | head -n 1 | cut -d' ' -f2)
printf 'DEVTOOLS clt=%s brew=%s\n' "$clt" "$version"
