#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Quince: adds -DSDL_X11_XTEST=OFF to SDL3's configure step (libxtst-dev absent; window unused by QEMU).
if [ "$1" = "/" ] || [ "${1#-S}" != "$1" ] || [ "$1" = "-S" ] || { [ -n "$1" ] && [ -d "$1" ]; }; then exec /usr/bin/cmake "$@" -DSDL_X11_XTEST=OFF; fi
for a in "$@"; do case "$a" in -DCMAKE_*|-G*) exec /usr/bin/cmake "$@" -DSDL_X11_XTEST=OFF;; esac; done
exec /usr/bin/cmake "$@"
