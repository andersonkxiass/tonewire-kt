#!/usr/bin/env bash
# Fetches the Neural Amp Modeler core and its dependencies, pinned, into vendor/nam-deps/.
#
# Not vendored like CLAP and VST3: Eigen alone is ~11 MB of headers, and the sources are only
# needed to rebuild libtonewire.dylib, which is committed. The folder is gitignored;
# build-tonewire-macos.sh runs this when it is missing.
#
# Licenses: NeuralAmpModelerCore MIT, nlohmann/json MIT (both ship in the NAM checkout),
# Eigen MPL-2.0 (header-only, used unmodified). See THIRD_PARTY_NOTICES.md (repository root).
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
dest="$here/vendor/nam-deps"

# Bump together: NAM pins its own Eigen as a submodule (git ls-tree HEAD Dependencies/eigen).
NAM_COMMIT=a17870c3b0dfc0a3a49dc053d6f34d6bd2e7a018
EIGEN_COMMIT=bc3b39870ecb690a623a3f49149a358b95c5781d

fetch() {
  local url="$1" commit="$2" dir="$3"
  if [ -d "$dir/.git" ] && [ "$(git -C "$dir" rev-parse HEAD)" = "$commit" ]; then
    echo "$(basename "$dir") already at ${commit:0:7}"
    return
  fi
  rm -rf "$dir"
  mkdir -p "$dir"
  git -C "$dir" init -q
  git -C "$dir" remote add origin "$url"
  git -C "$dir" fetch -q --depth 1 origin "$commit"
  git -C "$dir" checkout -q FETCH_HEAD
  echo "fetched $(basename "$dir") at ${commit:0:7}"
}

fetch https://github.com/sdatkinson/NeuralAmpModelerCore.git "$NAM_COMMIT" "$dest/NeuralAmpModelerCore"
fetch https://gitlab.com/libeigen/eigen.git "$EIGEN_COMMIT" "$dest/eigen"
