#!/bin/bash
# P8 A3: bundled tool paths come only from tool_path() (src/wsm-core/include/wsm/paths.hpp):
# no other source file joins a dev tool path itself. Usage: quince-no-tool-joins-tests.sh <repo>
set -u
repo=${1:?repo}
all=$(git -C "$repo" grep -nE 'cache/cargo/bin|qemu/current/bin' -- src); rc=$?
# rc 1 = no match at all (tool_path itself must match, so that is a broken check); >1 = git failed.
[ "$rc" -eq 0 ] || { echo "FAIL: git grep failed or found nothing (rc=$rc)"; exit 1; }
echo "$all" | grep -q '^src/wsm-core/include/wsm/paths.hpp:' || { echo "FAIL: tool_path not found"; exit 1; }
hits=$(echo "$all" | grep -v '^src/wsm-core/include/wsm/paths.hpp:') || true
if [ -n "$hits" ]; then echo "FAIL: tool paths joined outside tool_path():"; echo "$hits"; exit 1; fi
echo "ok"
