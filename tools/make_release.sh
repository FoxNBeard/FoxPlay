#!/bin/bash
# Build the standalone FoxPlay installer: a release build with every developer test hook compiled out,
# only the files the app needs (exe + the DLLs it actually loads, slim FFmpeg, WebView2 loader, licences),
# stripped, verified, then packaged with Inno Setup into dist/FoxPlay-Setup-<version>.exe.
#   --install   also install it for this user (skipped while FoxPlay is running)
# Run from the MSYS2 MINGW64 shell.
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
VER=$(sed -n 's/^project(FoxPlay VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
[ -f third-party/ffmpeg-slim/bin/avcodec-62.dll ] || tools/build_ffmpeg.sh
# Microsoft's WebView2 bootstrapper (setup runs it only on PCs without WebView2)
[ -f installer/MicrosoftEdgeWebview2Setup.exe ] || curl -sL -o installer/MicrosoftEdgeWebview2Setup.exe "https://go.microsoft.com/fwlink/p/?LinkId=2124703"

echo "== release build (no test hooks)"
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DFOXPLAY_TEST_HOOKS=OFF >/dev/null
cmake --build build-release --target FoxPlay

echo "== collect"
OUT=release/FoxPlay
rm -rf release && mkdir -p "$OUT"
cp build-release/FoxPlay.exe "$OUT/"
SEARCH=("$ROOT/third-party/ffmpeg-slim/bin" /mingw64/bin)
declare -A seen=()
queue=("$OUT/FoxPlay.exe")
while [ ${#queue[@]} -gt 0 ]; do
	bin="${queue[0]}"; queue=("${queue[@]:1}")
	[ -n "${seen[$bin]}" ] && continue
	seen[$bin]=1
	for name in $(objdump -p "$bin" | awk '/DLL Name:/ { sub(/\r$/, "", $3); print $3 }'); do
		for dir in "${SEARCH[@]}"; do
			if [ -f "$dir/$name" ]; then
				[ -f "$OUT/$name" ] || cp "$dir/$name" "$OUT/"
				queue+=("$OUT/$name")
				break
			fi
		done
	done
done
cp third-party/webview2/x64/WebView2Loader.dll "$OUT/"
strip --strip-unneeded "$OUT"/*.exe "$OUT"/*.dll 2>/dev/null || true
cp installer/THIRD-PARTY-NOTICES.txt "$OUT/"

echo "== verify"
if grep -a -q "FOXPLAY_TEST\|FOXPLAY_SCREEN\|FOXPLAY_AUTOPLAY\|Live check" "$OUT/FoxPlay.exe"; then
	echo "VERIFY-FAILED: test hooks found in the release exe"; exit 1
fi
missing=0
for f in "$OUT"/*.exe "$OUT"/*.dll; do
	for name in $(objdump -p "$f" | awk '/DLL Name:/ { sub(/\r$/, "", $3); print $3 }'); do
		if [ ! -f "$OUT/$name" ] && [ ! -f "/c/Windows/System32/$name" ] && [[ ! "$name" =~ ^(api-ms-win|ext-ms-win) ]]; then
			echo "MISSING: $(basename "$f") needs $name"; missing=1
		fi
	done
done
[ $missing = 0 ] || { echo "VERIFY-FAILED: missing DLLs"; exit 1; }
ls -la "$OUT" | awk 'NR>3 {printf "  %10s  %s\n", $5, $9}'
echo "  total $(du -sh "$OUT" | cut -f1)"

echo "== installer"
cp src/foxplay.ico "$OUT/foxplay-$(md5sum src/foxplay.ico | cut -c1-8).ico"
cmake --build build-release --target FoxPlayPack | grep -E "error|FAILED" || true
[ -x build-release/FoxPlayPack.exe ] || { echo "PACK-BUILD-FAILED"; exit 1; }
build-release/FoxPlayPack.exe "$(cygpath -w "$OUT")" "$(cygpath -w build-release/payload.bin)"
cmake -S . -B build-release -DFOXPLAY_PAYLOAD="$(cygpath -m build-release/payload.bin)" >/dev/null
cmake --build build-release --target FoxPlaySetup
mkdir -p dist
SETUP="dist/FoxPlay-Setup-$VER.exe"
cp build-release/FoxPlay-Setup.exe "$SETUP"
objdump -p "$SETUP" | awk '/DLL Name:/ { print "  uses " $3 }' | tr -d '\r'
echo "== privacy check"
python - "$OUT" "$SETUP" <<'PYEOF' || { echo "VERIFY-FAILED: personal data in release"; exit 1; }
import glob, re, sys
import os
# generic leaks, plus private words (your names, e-mail, username) from tools/private-words.txt, which is never committed
words = [r'gmail', r'msys64', r'[a-z]:[\\/]foxplay', r'/d/foxplay', r'c:[\\/]users', r'192\.168\.\d+\.\d+']
pw = os.path.join(os.path.dirname(sys.argv[2]), '..', 'tools', 'private-words.txt')
if os.path.exists(pw):
    words += [re.escape(l.strip()) for l in open(pw, encoding='utf-8') if l.strip() and not l.startswith('#')]
else:
    print('  note: tools/private-words.txt missing, only generic checks ran')
pat = re.compile(('(?i)(' + '|'.join(words) + ')').encode())
bad = 0
for f in glob.glob(sys.argv[1] + '/*') + [sys.argv[2]]:
    data = open(f, 'rb').read()
    # Microsoft's own WebView2 bootstrapper rides inside the setup unchanged; its text isn't ours to check
    if os.path.exists('installer/MicrosoftEdgeWebview2Setup.exe'):
        data = data.replace(open('installer/MicrosoftEdgeWebview2Setup.exe', 'rb').read(), b'')
    # check plain text and UTF-16 (Windows wide strings: every other byte is 0)
    for text in (data, data[::2], data[1::2]):
        for m in set(pat.findall(text)):
            print('  PRIVATE:', f, m[:60]); bad = 1
sys.exit(bad)
PYEOF
echo "  clean: no names, e-mail, user folders, build paths or home-network addresses"
echo "INSTALLER: $SETUP ($(du -h "$SETUP" | cut -f1))"
if [ "$1" = "--install" ]; then
	if tasklist 2>/dev/null | grep -qi '^FoxPlay.exe'; then
		echo "INSTALL-SKIPPED: FoxPlay is running"
	else
		MSYS2_ARG_CONV_EXCL="*" timeout 300 "$SETUP" --quiet --desktop && echo "INSTALLED"
	fi
fi
