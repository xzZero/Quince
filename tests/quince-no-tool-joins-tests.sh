#!/bin/bash
# P8 A3: bundled tool paths come only from tool_path() (src/wsm-core/include/wsm/paths.hpp):
# no other source file joins a dev tool path itself. Usage: quince-no-tool-joins-tests.sh <repo>
set -u
repo=${1:?repo}
hits=$(git -C "$repo" grep -nE 'cache/cargo/bin|qemu/current/bin' -- src | grep -v '^src/wsm-core/include/wsm/paths.hpp:') || true
if [ -n "$hits" ]; then echo "FAIL: tool paths joined outside tool_path():"; echo "$hits"; exit 1; fi
echo "ok"
