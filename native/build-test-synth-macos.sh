#!/usr/bin/env bash
# Builds the playback test fixture (testdata/tonewire_test_synth.c), a stand-in for
# FluidSynth, into a universal dylib beside itself.
#
# The result is committed, like the CLAP fixture: the playback tests need a synth binary
# to hand the engine, and building one at test time would make them depend on a toolchain.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
out="$here/testdata/libtonewire_test_synth.dylib"

clang -O2 -fPIC -dynamiclib \
  -arch arm64 -arch x86_64 \
  -mmacosx-version-min=11.0 \
  -install_name @rpath/libtonewire_test_synth.dylib \
  -o "$out" \
  "$here/testdata/tonewire_test_synth.c"

echo "built $out"
