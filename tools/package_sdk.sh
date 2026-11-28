#!/usr/bin/env bash
# The SDK archive of a release (docs/design/11-build.md): the standalone sdk/
# project is configured (no Qt, no zig, no compiler), `cmake --install
# --component sdk` puts the header, the CMake package and the licence texts
# into a stage, and a deterministic tar makes `roost-sdk-<sdk version>.tar.gz`
# of it: names sorted, mtime of the commit, owner 0, no name or time in the
# gzip header, modes normalised (the umask of the caller does not show). The
# same bytes hold for the same commit, GNU tar and `gzip -n` (the version of
# gzip may differ), not for the same SDK across commits: the mtime is the
# commit's, so two releases with an unchanged SDK ship `roost-sdk-0.1.tar.gz`
# of different bytes. The files are those
# of the install component; this script lists none of them. Prints the path
# of the archive on the last line.
#
# The archive has one top directory, roost-sdk-<version>/, which is what a
# plugin passes as CMAKE_PREFIX_PATH.
#
# Usage: tools/package_sdk.sh <out dir>
#   <out dir>  the build tree, the stage and the archive go here
# Needs GNU tar (the Linux runners have it; macOS: `brew install gnu-tar`, it
# is found as gtar).
set -euo pipefail

out=${1:?usage: tools/package_sdk.sh <out dir>}
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

tar=$(command -v gtar || command -v tar)
"$tar" --version 2>/dev/null | grep -q 'GNU tar' || {
    echo "package_sdk.sh: GNU tar is needed (--sort=name)" >&2
    exit 1
}

mkdir -p "$out"
out=$(cd "$out" && pwd)
build=$out/build
stage=$out/stage
rm -rf "$build" "$stage"

# The version is the one the project computes from the header and writes to
# roost-sdk-version.txt in its build tree (sdk/CMakeLists.txt), not a second
# parse of the header here.
cmake -S "$root/sdk" -B "$build" >/dev/null
version=$(cat "$build/roost-sdk-version.txt" 2>/dev/null || true)
[[ "$version" =~ ^[0-9]+\.[0-9]+$ ]] || {
    echo "package_sdk.sh: no SDK version in $build/roost-sdk-version.txt (got '$version')" >&2
    exit 1
}

name=roost-sdk-$version
cmake --install "$build" --prefix "$stage/$name" --component sdk >/dev/null

# The time of the commit; a tree with no git (a source archive) gives
# SOURCE_DATE_EPOCH.
epoch=${SOURCE_DATE_EPOCH:-$(git -C "$root" log -1 --format=%ct)}

archive=$out/$name.tar.gz
rm -f "$archive"
"$tar" --create --file=- --directory="$stage" \
    --sort=name --mtime="@$epoch" --owner=0 --group=0 --numeric-owner \
    --mode=u+rwX,go+rX,go-w \
    --format=gnu "$name" | gzip -n -9 >"$archive"

echo "$archive"
