#!/bin/bash
# Slim FFmpeg for FoxPlay: only the H.264/H.265 decoders + parsers with D3D11VA, nothing else
# (no formats, encoders, filters, network, external libs). Output: third-party/ffmpeg-slim (DLLs + headers).
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$ROOT/third-party/ffmpeg-8.0.1"
OUT="$ROOT/third-party/ffmpeg-slim"
cd "$SRC"
./configure --prefix="$OUT" --target-os=mingw32 --arch=x86_64 \
	--enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
	--disable-autodetect --disable-everything --disable-network \
	--disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
	--enable-w32threads --enable-d3d11va \
	--enable-decoder=h264,hevc --enable-parser=h264,hevc \
	--enable-avformat --enable-muxer=mp4 --enable-protocol=file \
	--enable-hwaccel=h264_d3d11va,h264_d3d11va2,hevc_d3d11va,hevc_d3d11va2 \
	--extra-ldflags="-static-libgcc"
# privacy: the configure line is embedded in the DLLs; don't ship this PC's folder layout
sed -i "s#$OUT#/usr/local#g" config.h
make -j16
make install
echo FFMPEG-OK
ls -la "$OUT/bin"
