#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Quince: adds options to SDL3's configure step. XTEST is off (libxtst-dev absent; window unused by QEMU). The video
# backends the reproducible build uses are on explicitly, so CI and a local host configure the same ones; each needs
# the dev packages tests/qemu-gate-tests.sh maps to it in scripts/build-deps-apt.txt.
O="-DSDL_X11_XTEST=OFF -DSDL_X11=ON -DSDL_WAYLAND=ON -DSDL_WAYLAND_LIBDECOR=ON -DSDL_KMSDRM=ON -DSDL_DBUS=ON -DSDL_IBUS=ON"
if [ "$1" = "/" ] || [ "${1#-S}" != "$1" ] || [ "$1" = "-S" ] || { [ -n "$1" ] && [ -d "$1" ]; }; then exec /usr/bin/cmake "$@" $O; fi
for a in "$@"; do case "$a" in -DCMAKE_*|-G*) exec /usr/bin/cmake "$@" $O;; esac; done
exec /usr/bin/cmake "$@"
