#!/usr/bin/env bash
# Builds the CLAP test fixture (testdata/tonewire_test_gain.c) into a .clap bundle beside
# itself, laid out the way macOS expects so the host's bundle resolution is exercised too.
#
# The result is committed: the host tests need a real plugin binary to load, and building
# one at test time would make them depend on a toolchain.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
bundle="$here/testdata/TonewireTestGain.clap"
name="TonewireTestGain"

rm -rf "$bundle"
mkdir -p "$bundle/Contents/MacOS"

clang -O2 -fPIC -dynamiclib \
  -arch arm64 -arch x86_64 \
  -mmacosx-version-min=11.0 \
  -I"$here/vendor/clap" \
  -o "$bundle/Contents/MacOS/$name" \
  "$here/testdata/tonewire_test_gain.c"

cat > "$bundle/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>$name</string>
  <key>CFBundleIdentifier</key><string>io.github.andersonkxiass.tonewire.test.gain</string>
  <key>CFBundleName</key><string>$name</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
</dict>
</plist>
PLIST

echo "built $bundle"
