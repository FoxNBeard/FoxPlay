#!/bin/bash
# FoxPlay: build and copy the app to app/
# Run: C:\msys64\usr\bin\env.exe MSYSTEM=MINGW64 CHERE_INVOKING=1 /usr/bin/bash -lc "tools/build.sh"  (from the FoxPlay folder)
# Needs (MSYS2 MINGW64):
#   pacman -S --needed mingw-w64-x86_64-{toolchain,cmake,ninja,pkgconf,python,python-protobuf,sdl3,ffmpeg,openssl,opus,json-c,libevent,miniupnpc}
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target FoxPlay
echo "BUILD-OK"
"$ROOT/tools/deploy.sh"
