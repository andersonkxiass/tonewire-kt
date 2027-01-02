#!/usr/bin/env bash
# Builds the portable engine on Linux, in a container, and runs its smoke test there.
#
#   native/check-portable-linux.sh
#
# The portable set is the engine and what it pulls through its seams: the built-in effects,
# the FluidSynth source, miniaudio for output, and no plugin hosting. If this builds and
# passes with gcc on Linux, nothing in it depends on macOS. Requires Docker.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
image="${TONEWIRE_LINUX_IMAGE:-gcc:14}"

docker run --rm -v "$here":/src:ro -w /tmp "$image" bash -euc '
  portable="tonewire_audio.c tonewire_effects.c tonewire_chain.c tonewire_tracks.c tonewire_limiter.c tonewire_synth_fluidsynth.c tonewire_plugins_none.c"
  for f in $portable; do
    gcc -std=c11 -O2 -Wall -Wextra -Werror -fPIC -c /src/$f -o ${f%.c}.o
  done
  # miniaudio is vendored as it ships; held to its own warnings, not ours.
  gcc -std=c11 -O2 -fPIC -c /src/tonewire_device_miniaudio.c -o tonewire_device_miniaudio.o
  gcc -std=c11 -O2 -Wall -Wextra -Werror -c /src/testdata/tonewire_core_smoke.c -o smoke.o
  gcc -o smoke *.o -lm -lpthread -ldl
  echo "built with $(gcc --version | head -1) on $(uname -sm)"
  ./smoke
'
