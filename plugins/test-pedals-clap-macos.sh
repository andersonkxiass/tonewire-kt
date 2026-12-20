#!/usr/bin/env bash
# Builds Tonewire Pedals.clap and checks it from a minimal host (pedals/test_pedals_host.c).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
"$here/build-pedals-clap-macos.sh"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
clang -std=c11 -O2 -Wall -I"$here/../native/vendor/clap" -o "$work/test_pedals_host" "$here/pedals/test_pedals_host.c"
"$work/test_pedals_host" "$here/build/Tonewire Pedals.clap"
