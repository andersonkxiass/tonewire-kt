#!/usr/bin/env bash
# Builds the native desktop audio engine and drops the result into the resource bundles
# the app extracts at startup, appending it to each manifest.
#
# Requires the Xcode command line tools. Re-run after editing any of the sources below.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
# The engine's resource folder; NativeBundle extracts it at runtime.
res="$here/../src/main/resources/tonewire"
lib="libtonewire.dylib"

# Neural Amp Modeler: fetched, not vendored (Eigen is ~11 MB). Pinned in the script.
nam="$here/vendor/nam-deps"
[ -d "$nam/NeuralAmpModelerCore/NAM" ] && [ -d "$nam/eigen/Eigen" ] || "$here/fetch-nam-sources.sh"

# C, Objective-C and C++ in one library, so objects are compiled separately and linked
# together — the VST3 host is C++ and brings a little of the SDK's own code with it.
c_sources=(tonewire_audio.c tonewire_effects.c tonewire_clap.c tonewire_bridge.c tonewire_live.c tonewire_limiter.c)
m_sources=(tonewire_platform_window.m tonewire_live_permission.m)
cpp_sources=(tonewire_vst3.cpp tonewire_vst3_iids.cpp
             vendor/vst3/pluginterfaces/base/funknown.cpp
             vendor/vst3/pluginterfaces/base/coreiids.cpp
             vendor/vst3/pluginterfaces/base/conststringtable.cpp
             vendor/vst3/pluginterfaces/base/ustring.cpp)

build() {
  local arch="$1" dir="$2"
  echo "building $lib for $arch"
  local work
  work="$(mktemp -d)"
  local objects=()

  for src in "${c_sources[@]}"; do
    clang -O2 -fPIC -arch "$arch" -mmacosx-version-min=11.0 \
      -I"$here/vendor/clap" -c "$here/$src" -o "$work/$(basename "$src").o"
    objects+=("$work/$(basename "$src").o")
  done
  for src in "${m_sources[@]}"; do
    clang -O2 -fPIC -fobjc-arc -arch "$arch" -mmacosx-version-min=11.0 \
      -c "$here/$src" -o "$work/$(basename "$src").o"
    objects+=("$work/$(basename "$src").o")
  done
  # NAM and its wrapper: C++20, and -O3 because this is the costliest thing in the live
  # callback. Objects are named by path - NAM has two files called model.cpp.
  #
  # On Intel, AVX2+FMA: measured 25% less CPU for a standard capture than the SSE2
  # baseline. That needs a Haswell or newer - every Intel Mac macOS 11 supports except the
  # 2013 Mac Pro. Apple silicon uses NEON either way.
  local nam_simd=()
  [ "$arch" = "x86_64" ] && nam_simd=(-mavx2 -mfma)
  local nam_sources
  nam_sources="$(cd "$nam/NeuralAmpModelerCore" && find NAM -name '*.cpp' | sort)"
  for src in $nam_sources "OWN/tonewire_nam.cpp"; do
    local file="$nam/NeuralAmpModelerCore/$src"
    [ "$src" = "OWN/tonewire_nam.cpp" ] && file="$here/tonewire_nam.cpp"
    local obj="$work/nam_$(echo "$src" | tr '/' '_').o"
    clang++ -std=c++20 -O3 -DNDEBUG -fPIC -arch "$arch" -mmacosx-version-min=11.0 ${nam_simd[@]+"${nam_simd[@]}"} \
      -I"$nam/NeuralAmpModelerCore" -I"$nam/NeuralAmpModelerCore/Dependencies/nlohmann" \
      -I"$nam/eigen" -c "$file" -o "$obj"
    objects+=("$obj")
  done

  for src in "${cpp_sources[@]}"; do
    clang++ -std=c++17 -O2 -fPIC -arch "$arch" -mmacosx-version-min=11.0 \
      -I"$here/vendor/vst3" -I"$here/vendor/clap" \
      -c "$here/$src" -o "$work/$(basename "$src").o"
    objects+=("$work/$(basename "$src").o")
  done

  clang++ -dynamiclib -arch "$arch" -mmacosx-version-min=11.0 \
    -install_name "@loader_path/$lib" \
    -framework Cocoa -framework AVFoundation -framework AudioToolbox -framework AudioUnit \
    -framework CoreAudio -framework CoreFoundation \
    -o "$dir/$lib" "${objects[@]}"

  rm -rf "$work"

  # The loader can't list jar resources, so the manifest is what drives extraction.
  local manifest="$dir/manifest.txt"
  grep -qxF "$lib" "$manifest" 2>/dev/null || echo "$lib" >> "$manifest"
}

build arm64 "$res/macos-aarch64"
build x86_64 "$res/macos-x86_64"

echo "done"
