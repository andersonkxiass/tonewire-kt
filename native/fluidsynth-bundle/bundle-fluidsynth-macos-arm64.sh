#!/usr/bin/env bash
#
# Builds the macOS **arm64** FluidSynth bundle (companion to bundle-fluidsynth-macos.sh,
# which does the host arch from an installed `brew install fluid-synth`).
#
# Apple-silicon binaries can't be produced from an x86_64 host via `brew install`, so this
# downloads the arm64 Homebrew *bottles* for FluidSynth + its whole runtime dependency
# closure straight from ghcr.io, extracts the dylibs, and rewrites every install name /
# cross-reference to @loader_path so the set is self-contained (install_name_tool and
# codesign operate cross-arch). Output: resources/native/macos-aarch64/.
#
# NOTE: install_name_tool/codesign can rewrite+sign arm64 dylibs from an x86_64 host, but
# the result can only be *run* on Apple silicon — verify there.
#
set -euo pipefail
cd "$(dirname "$0")/../.."   # repo root

OUT="src/jvmMain/resources/native/macos-aarch64"
# Runtime dependency closure of fluid-synth (brew deps fluid-synth + the formula itself).
FORMULAE=(fluid-synth glib gettext libunistring pcre2 libogg flac libvorbis mpg123 libsndfile portaudio opus lame readline)
TAGS=(arm64_tahoe arm64_sequoia arm64_sonoma)

STAGE="$(mktemp -d)"; trap 'rm -rf "$STAGE"' EXIT
echo "Downloading arm64 bottles -> $STAGE"

for f in "${FORMULAE[@]}"; do
  api="$(curl -fsSL "https://formulae.brew.sh/api/formula/${f}.json")"
  url=""
  for tag in "${TAGS[@]}"; do
    url="$(printf '%s' "$api" | python3 -c "import json,sys;print(json.load(sys.stdin)['bottle']['stable']['files'].get('$tag',{}).get('url',''))")"
    [ -n "$url" ] && { echo "  $f: $tag"; break; }
  done
  [ -n "$url" ] || { echo "  $f: NO arm64 bottle found"; exit 1; }
  tok="$(curl -fsSL "https://ghcr.io/token?service=ghcr.io&scope=repository:homebrew/core/${f}:pull" | python3 -c "import json,sys;print(json.load(sys.stdin)['token'])")"
  curl -fsSL -H "Authorization: Bearer $tok" "$url" -o "$STAGE/$f.tar.gz"
  tar -xzf "$STAGE/$f.tar.gz" -C "$STAGE"
done

rm -rf "$OUT"; mkdir -p "$OUT"

python3 - "$STAGE" "$OUT" <<'PY'
import subprocess, sys, os, re, glob, shutil
stage, out = sys.argv[1], sys.argv[2]

def run(*a): return subprocess.run(a, capture_output=True, text=True).stdout
def install_name(p):
    lines = run("otool","-D",p).splitlines()
    return os.path.basename(lines[1].strip()) if len(lines) > 1 else os.path.basename(p)
def deps(p):
    out = run("otool","-L",p).splitlines()[1:]
    return [m.group(1) for l in out if (m:=re.match(r'\s+(\S+)', l))]

# Index every extracted dylib by install-name basename (skip versioned symlinks)...
index = {}
for p in glob.glob(f"{stage}/**/lib/*.dylib", recursive=True):
    if os.path.islink(p): continue
    index[install_name(p)] = p
# ...then keep only the actual dependency closure reachable from libfluidsynth (not every
# stray lib shipped in the bottles), so the bundle stays minimal.
files = {}
def walk(base):
    if base in files: return
    p = index.get(base)
    if not p: return                    # system lib or not provided by our bottles
    files[base] = p
    for d in deps(p):
        if d.startswith("/usr/lib") or d.startswith("/System/"): continue
        walk(os.path.basename(d))
walk(next(b for b in index if b.startswith("libfluidsynth")))
print(f"  {len(files)} dylibs in closure (of {len(index)} shipped in bottles)")

basenames = set(files)
for base, src in files.items():
    shutil.copy(src, os.path.join(out, base)); os.chmod(os.path.join(out, base), 0o644)

for base in files:
    dest = os.path.join(out, base)
    subprocess.run(["install_name_tool","-id",f"@loader_path/{base}",dest], check=True)
    for d in deps(dest):
        b = os.path.basename(d)
        if b in basenames and not d.startswith("@loader_path/"):
            subprocess.run(["install_name_tool","-change",d,f"@loader_path/{b}",dest], check=True)
    subprocess.run(["codesign","-f","-s","-",dest], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

fluid_base = next(b for b in basenames if b.startswith("libfluidsynth"))
alias = os.path.join(out, "libfluidsynth.dylib")
shutil.copy(os.path.join(out, fluid_base), alias)
subprocess.run(["install_name_tool","-id","@loader_path/libfluidsynth.dylib",alias], check=True)
subprocess.run(["codesign","-f","-s","-",alias], check=True,
               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
print(f"  alias: libfluidsynth.dylib -> {fluid_base}")
PY

( cd "$OUT" && ls -1 *.dylib > manifest.txt )

echo "Bundled into $OUT:"; ls -1 "$OUT"
echo
echo "Verifying arch (arm64) + self-containment + signature:"
BAD=0
for f in "$OUT"/*.dylib; do
  arch="$(lipo -archs "$f" 2>/dev/null)"
  [ "$arch" = "arm64" ] || { echo "  WRONG ARCH ($arch): $(basename "$f")"; BAD=1; }
  codesign -v "$f" 2>/dev/null || { echo "  BAD SIGNATURE: $(basename "$f")"; BAD=1; }
  while read -r ref; do
    case "$ref" in
      @loader_path/*|/usr/lib/*|/System/*|"") ;;
      *) echo "  LEAK in $(basename "$f"): $ref"; BAD=1 ;;
    esac
  done < <(otool -L "$f" | tail -n +2 | awk '{print $1}')
done
[ "$BAD" -eq 0 ] && echo "  OK — all arm64, ad-hoc signed, references @loader_path/system only." || { echo "  FAILED"; exit 1; }
