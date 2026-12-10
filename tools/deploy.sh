#!/bin/bash
# Copy FoxPlay.exe + every MSYS2 DLL they import (recursively) into app-next, then swap into app/.
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
rm -rf app-next && mkdir -p app-next
cp build/FoxPlay.exe app-next/

declare -A seen=()
queue=(app-next/FoxPlay.exe)
while [ ${#queue[@]} -gt 0 ]; do
	bin="${queue[0]}"; queue=("${queue[@]:1}")
	[ -n "${seen[$bin]}" ] && continue
	seen[$bin]=1
	for name in $(objdump -p "$bin" | awk '/DLL Name:/ { sub(/\r$/, "", $3); print $3 }'); do
		src=""
		for dir in "$ROOT/third-party/ffmpeg-slim/bin" /mingw64/bin; do
			[ -f "$dir/$name" ] && { src="$dir/$name"; break; }
		done
		[ -n "$src" ] || continue
		[ -f "app-next/$name" ] || cp "$src" app-next/
		queue+=("app-next/$name")
	done
done
cp README.md app-next/README.md 2>/dev/null || true
# Microsoft Edge WebView2 loader (the "Sign in with PlayStation" window)
cp third-party/webview2/x64/WebView2Loader.dll app-next/
echo "Deployed $(ls app-next | wc -l) files, $(du -sh app-next | cut -f1)"
if tasklist 2>/dev/null | grep -qi FoxPlay.exe; then
	echo "APP-IN-USE: new build left in app-next (close FoxPlay, then rerun tools/deploy.sh)"
	exit 0
fi
rm -rf app-prev
[ -d app ] && mv app app-prev
mv app-next app
# Windows caches exe icons by path: refresh so the desktop/taskbar icon follows the new build
ie4uinit.exe -show >/dev/null 2>&1 || true
echo "DEPLOY-OK"
# (the installer is built separately from a clean release build: tools/make_release.sh [--install])
