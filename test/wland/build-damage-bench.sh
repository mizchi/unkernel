#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 mizchi
# Cross-build for Debian using host Wayland headers and the guest's libwayland-client ABI.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
. "$here/../../guest/lib/env.sh"
need_zig
out=${1:-"$build/wland/kw-damage-bench"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
protocols=$(pkg-config --variable=pkgdatadir wayland-protocols)
headers=$(pkg-config --variable=includedir wayland-client)
xml="$protocols/stable/xdg-shell/xdg-shell.xml"
wayland-scanner client-header "$xml" "$work/xdg-shell-client.h"
wayland-scanner private-code "$xml" "$work/xdg-shell.c"
mkdir -p "$work/include" "$(dirname "$out")"
cp "$headers"/wayland-*.h "$work/include/"
cc=("$zig" cc -target aarch64-linux-gnu.2.36 -mcpu=generic)
"${cc[@]}" -O2 -Wall -I "$work/include" -I "$work" -c "$here/damage-bench.c" -o "$work/client.o"
"${cc[@]}" -O2 -I "$work/include" -c "$work/xdg-shell.c" -o "$work/xdg-shell.o"
# The real definitions are resolved from Debian's library at runtime.
nm -u "$work/client.o" "$work/xdg-shell.o" | awk '$1=="U" && $2 ~ /^wl_/ {print $2}' | sort -u |
	awk '/_interface$/ { print "char " $0 "[1];"; next } { print "void " $0 "(void) {}" }' > "$work/stubs.c"
"${cc[@]}" -shared -nostdlib -Wl,-soname,libwayland-client.so.0 -o "$work/libwayland-client.so.0" "$work/stubs.c"
"${cc[@]}" -s -o "$out" "$work/client.o" "$work/xdg-shell.o" "$work/libwayland-client.so.0"
