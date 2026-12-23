#!/usr/bin/env bash
# Builds the out-of-process plugin host child binary and places it in the native bundle,
# so it ships and is extracted alongside the audio engine.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
res="$here/../src/jvmMain/resources/tonewire"
name="tonewire-plugin-host"

build() {
  local arch="$1" dir="$2"
  echo "building $name for $arch"
  local work
  work="$(mktemp -d)"
  clang -O2 -arch "$arch" -mmacosx-version-min=11.0 -I"$here/vendor/clap" \
    -c "$here/tonewire_plugin_host.c" -o "$work/host.o"
  clang -O2 -arch "$arch" -mmacosx-version-min=11.0 -I"$here/vendor/clap" \
    -c "$here/tonewire_clap.c" -o "$work/clap.o"
  clang -O2 -arch "$arch" -mmacosx-version-min=11.0 \
    -c "$here/tonewire_effects.c" -o "$work/effects.o"
  clang -O2 -arch "$arch" -mmacosx-version-min=11.0 -fobjc-arc \
    -c "$here/tonewire_platform_window.m" -o "$work/window.o"
  clang++ -std=c++17 -O2 -arch "$arch" -mmacosx-version-min=11.0 -I"$here/vendor/vst3" \
    -c "$here/tonewire_vst3.cpp" -o "$work/vst3.o"
  clang++ -std=c++17 -O2 -arch "$arch" -mmacosx-version-min=11.0 -I"$here/vendor/vst3" \
    -c "$here/tonewire_vst3_iids.cpp" -o "$work/iids.o"
  for extra in funknown coreiids conststringtable ustring; do
    clang++ -std=c++17 -O2 -arch "$arch" -mmacosx-version-min=11.0 -I"$here/vendor/vst3" \
      -c "$here/vendor/vst3/pluginterfaces/base/$extra.cpp" -o "$work/$extra.o"
  done

  clang++ -arch "$arch" -mmacosx-version-min=11.0 -framework Cocoa -framework CoreFoundation \
    -o "$dir/$name" "$work"/*.o
  rm -rf "$work"

  local manifest="$dir/manifest.txt"
  grep -qxF "$name" "$manifest" 2>/dev/null || echo "$name" >> "$manifest"
}

build arm64 "$res/macos-aarch64"
build x86_64 "$res/macos-x86_64"
echo "done"
