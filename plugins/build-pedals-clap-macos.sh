#!/usr/bin/env bash
# Builds plugins/pedals into "Tonewire Pedals.clap" (arm64 + x86_64) under plugins/build/.
#
#   plugins/build-pedals-clap-macos.sh            # build only
#   plugins/build-pedals-clap-macos.sh --install  # and copy to ~/Library/Audio/Plug-Ins/CLAP
#
# The DSP is native/tonewire_effects.c, compiled in as it is: no engine, no NAM, no JVM.
# Requires the Xcode command line tools.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
native="$here/../native"
name="Tonewire Pedals"
# Hosts find the executable through CFBundleExecutable in the Info.plist below.
exe="TonewirePedals"
bundle="$here/build/$name.clap"

rm -rf "$bundle"
mkdir -p "$bundle/Contents/MacOS"

clang -std=c11 -O2 -Wall -Wextra -fPIC -dynamiclib \
  -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 \
  -fvisibility=hidden \
  -I"$native" -I"$native/vendor/clap" \
  -o "$bundle/Contents/MacOS/$exe" \
  "$here/pedals/tonewire_pedals_clap.c" "$native/tonewire_effects.c" "$native/tonewire_limiter.c"

cat > "$bundle/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>$exe</string>
  <key>CFBundleIdentifier</key><string>io.github.andersonkxiass.tonewire.pedals</string>
  <key>CFBundleName</key><string>$name</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>0.1.0</string>
</dict>
</plist>
PLIST

# Ad-hoc signature: enough to load on this Mac. To give the plugin to someone else, sign
# with a Developer ID and notarize instead, or macOS will refuse to load it.
codesign --force --sign - "$bundle"

echo "built $bundle"

if [ "${1:-}" = "--install" ]; then
  dest="$HOME/Library/Audio/Plug-Ins/CLAP"
  mkdir -p "$dest"
  rm -rf "$dest/$name.clap"
  cp -R "$bundle" "$dest/"
  echo "installed to $dest/$name.clap"
fi
