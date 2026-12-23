#!/usr/bin/env bash
# Builds the native desktop audio engine and drops the result into the resource bundles
# the app extracts at startup, appending it to each manifest.
#
#   native/build-tonewire-macos.sh                 # arm64 and x86_64: what gets committed
#   native/build-tonewire-macos.sh --arch native   # only this Mac's architecture: for iterating
#   native/build-tonewire-macos.sh --arch arm64    # or name one
#   native/build-tonewire-macos.sh --clean         # drop the kept objects first
#
# The compiling is native/Makefile's: in parallel, and incremental. Objects are kept in
# native/build/, so after the first build only what changed is compiled again.
#
# Requires the Xcode command line tools. Re-run after editing any native source.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
# The engine's resource folder; NativeBundle extracts it at runtime.
res="$here/../src/jvmMain/resources/tonewire"
lib="libtonewire.dylib"

archs=(arm64 x86_64)
clean=0
while [ $# -gt 0 ]; do
  case "$1" in
    --arch)
      [ $# -ge 2 ] || { echo "--arch needs a value: arm64, x86_64 or native" >&2; exit 2; }
      case "$2" in
        native) archs=("$(uname -m)") ;;
        arm64 | x86_64) archs=("$2") ;;
        *) echo "unknown architecture: $2 (arm64, x86_64 or native)" >&2; exit 2 ;;
      esac
      shift 2
      ;;
    --clean) clean=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

# Neural Amp Modeler: fetched, not vendored (Eigen is ~11 MB). Pinned in the script.
nam="$here/vendor/nam-deps"
[ -d "$nam/NeuralAmpModelerCore/NAM" ] && [ -d "$nam/eigen/Eigen" ] || "$here/fetch-nam-sources.sh"

if [ "$clean" = 1 ]; then make -C "$here" clean; fi

jobs="$(sysctl -n hw.ncpu)"
for arch in "${archs[@]}"; do
  case "$arch" in
    arm64) dir="$res/macos-aarch64" ;;
    x86_64) dir="$res/macos-x86_64" ;;
  esac
  echo "building $lib for $arch ($jobs jobs)"
  make -C "$here" -j"$jobs" ARCH="$arch" --no-print-directory
  cp "$here/build/$arch/$lib" "$dir/$lib"

  # The loader can't list jar resources, so the manifest is what drives extraction.
  manifest="$dir/manifest.txt"
  grep -qxF "$lib" "$manifest" 2>/dev/null || echo "$lib" >> "$manifest"
done

if [ "${#archs[@]}" -lt 2 ]; then
  echo "note: only ${archs[*]} was rebuilt; build both before committing the libraries"
fi
echo "done"
