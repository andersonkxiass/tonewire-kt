#!/usr/bin/env bash
#
# Bundles FluidSynth + its full dependency chain into the desktop app resources so the app
# is standalone (no `brew install fluid-synth` required on the end user's machine).
#
# It copies libfluidsynth.dylib and every non-system dylib it transitively depends on into
# src/jvmMain/resources/native/macos-<arch>/, then rewrites every install
# name / cross-reference to @loader_path/<lib> so the set loads self-contained from whatever
# directory it is extracted to at runtime. Each dylib is ad-hoc re-signed (install_name_tool
# invalidates the signature).
#
# Source of the binaries: Homebrew (`brew install fluid-synth`). Re-run after upgrading.
#
set -euo pipefail
cd "$(dirname "$0")/../.."   # repo root

ARCH="$(uname -m)"           # x86_64 or arm64
OUT="src/jvmMain/resources/native/macos-${ARCH}"

TOP="$(ls /usr/local/opt/fluid-synth/lib/libfluidsynth.*.dylib 2>/dev/null | head -1 || true)"
[ -n "$TOP" ] || TOP="$(ls /opt/homebrew/opt/fluid-synth/lib/libfluidsynth.*.dylib 2>/dev/null | head -1 || true)"
[ -n "$TOP" ] || { echo "libfluidsynth not found — run: brew install fluid-synth"; exit 1; }

echo "Bundling FluidSynth for macOS-${ARCH} from: $TOP"
rm -rf "$OUT"; mkdir -p "$OUT"

python3 - "$TOP" "$OUT" <<'PY'
import subprocess, sys, os, re, glob, shutil

top, out = sys.argv[1], sys.argv[2]

def run(*a): return subprocess.run(a, capture_output=True, text=True).stdout
def install_name(p):                       # the dylib's own id (LC_ID_DYLIB)
    lines = run("otool","-D",p).splitlines()
    return lines[1].strip() if len(lines) > 1 else os.path.basename(p)
def deps(p):
    out = run("otool","-L",p).splitlines()[1:]
    return [re.match(r'\s+(\S+)', l).group(1) for l in out if re.match(r'\s+(\S+)', l)]
def is_system(ref):
    return ref.startswith("/usr/lib") or ref.startswith("/System/")
def resolve(ref):                          # ref (possibly @rpath/...) -> real file path
    base = os.path.basename(ref)
    for c in (ref, f"/usr/local/lib/{base}", f"/usr/local/opt/fluid-synth/lib/{base}"):
        if os.path.exists(c): return os.path.realpath(c)
    g = glob.glob(f"/usr/local/Cellar/**/{base}", recursive=True)
    return os.path.realpath(g[0]) if g else None

# 1. Walk the dependency closure (real file path -> install-name basename)
seen = {}
def walk(p):
    rp = os.path.realpath(p)
    if rp in seen: return
    seen[rp] = os.path.basename(install_name(p))
    for d in deps(p):
        if is_system(d): continue
        r = resolve(d)
        if r: walk(r)
walk(top)

basenames = set(seen.values())
print(f"  {len(seen)} dylibs in closure")

# 2. Copy each to OUT under its install-name basename
for rp, base in seen.items():
    shutil.copy(rp, os.path.join(out, base)); os.chmod(os.path.join(out, base), 0o644)

# 3. Rewrite id + every dep whose basename is in our set -> @loader_path/<basename>
for rp, base in seen.items():
    dest = os.path.join(out, base)
    subprocess.run(["install_name_tool","-id",f"@loader_path/{base}",dest], check=True)
    for d in deps(dest):
        b = os.path.basename(d)
        if b in basenames and not d.startswith("@loader_path/"):
            subprocess.run(["install_name_tool","-change",d,f"@loader_path/{b}",dest], check=True)
    subprocess.run(["codesign","-f","-s","-",dest], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

# 4. Provide a plain libfluidsynth.dylib alias so JNA's Native.load("fluidsynth") finds it
fluid_base = next(b for b in basenames if b.startswith("libfluidsynth"))
alias = os.path.join(out, "libfluidsynth.dylib")
shutil.copy(os.path.join(out, fluid_base), alias)
subprocess.run(["install_name_tool","-id","@loader_path/libfluidsynth.dylib",alias], check=True)
subprocess.run(["codesign","-f","-s","-",alias], check=True,
               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
print(f"  alias: libfluidsynth.dylib -> {fluid_base}")
PY

# Manifest of files to extract at runtime (jar resources can't be directory-listed).
( cd "$OUT" && ls -1 *.dylib > manifest.txt )

echo "Bundled into $OUT:"
ls -1 "$OUT"
echo
echo "Verifying self-containment (every non-system ref must be @loader_path):"
BAD=0
for f in "$OUT"/*.dylib; do
  while read -r ref; do
    case "$ref" in
      @loader_path/*|/usr/lib/*|/System/*) ;;
      "") ;;
      *) echo "  LEAK in $(basename "$f"): $ref"; BAD=1 ;;
    esac
  done < <(otool -L "$f" | tail -n +2 | awk '{print $1}')
done
[ "$BAD" -eq 0 ] && echo "  OK — all references are @loader_path or system frameworks." || { echo "  FAILED"; exit 1; }
