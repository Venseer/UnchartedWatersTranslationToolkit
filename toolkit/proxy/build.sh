#!/bin/sh
# Usage: build.sh [dev]
# Builds ddraw.dll with clang + lld and Wine's headers/import libraries.
set -e
cd "$(dirname "$0")"
out=build/ddraw.dll; def=
[ "$1" = dev ] && out=build/ddraw-dev.dll && def=-DDEV
mkdir -p build
W=${WINE_LIBS:-/usr/lib/wine/i386-windows}
clang --target=i686-windows-gnu -O2 -Wall -Wextra -Wno-ignored-attributes -Wno-pragma-pack \
  -fno-builtin -fno-stack-protector -mno-stack-arg-probe -mno-sse \
  -isystem "${WINE_INC:-/usr/include/wine}/msvcrt" -isystem "${WINE_INC:-/usr/include/wine}/windows" \
  $def -c ddraw.c -o "$out.o"
ld.lld -m i386pe --shared -e _DllMain@12 --enable-stdcall-fixup -o "$out" "$out.o" ddraw.def \
  "$W/libkernel32.a" "$W/libuser32.a" "$W/libgdi32.a"
