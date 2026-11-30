#!/usr/bin/env bash
# The full version of a macOS bundle (docs/design/11-build.md): the key
# RoostVersion of Contents/Info.plist, which is X.Y.Z of a release and
# X.Y.Z-beta.YYYYMMDD.HHMM of a beta; a bundle released before that key
# existed has CFBundleShortVersionString only, and that is its version.
# CFBundleVersion is the stamp of the build, not a part of the version.
#
#   tools/bundle_version.sh <roost.app>
#       prints the version.
#   tools/bundle_version.sh --check <roost.app> [<roost.dmg>]
#       ties it to the rest: `Contents/MacOS/roostd --version` starts with
#       `roostd <version> (`, and the .dmg is called roost-<version>-macos-<arch>.dmg
#       (tools/package_macos.sh). One `ok:` or `FAIL:` line per check; exit 1
#       on a failure. Used by tools/check_bundle.sh.
#
# Reads the plist with python3 (plistlib, XML or binary), which a Linux runner
# has as well as a Mac: tools/bundle_version_test.sh runs on both.
set -uo pipefail

usage="usage: tools/bundle_version.sh [--check] <roost.app> [<roost.dmg>]"
check=false
if [ "${1:-}" = --check ]; then
    check=true
    shift
fi
app=${1:?$usage}
dmg=${2:-}
if [ "$check" = false ] && [ -n "$dmg" ]; then
    echo "$usage" >&2
    exit 2
fi
plist=$app/Contents/Info.plist
if [ ! -f "$plist" ]; then
    echo "FAIL: $plist is not a file" >&2
    exit 1
fi

# The string value of a key of Info.plist; nothing when it is missing.
read_key() {
    python3 -I -c '
import plistlib, sys
with open(sys.argv[1], "rb") as f:
    value = plistlib.load(f).get(sys.argv[2])
if isinstance(value, str):
    print(value)
' "$plist" "$1"
}

version=$(read_key RoostVersion)
if [ -z "$version" ]; then
    version=$(read_key CFBundleShortVersionString)
fi
if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-beta\.[0-9]{8}\.[0-9]{4})?$ ]]; then
    echo "FAIL: the version of $app is '$version': not X.Y.Z or X.Y.Z-beta.YYYYMMDD.HHMM" >&2
    exit 1
fi

if [ "$check" = false ]; then
    echo "$version"
    exit 0
fi

failed=0
echo "ok:   the version of the bundle is $version"
roostd=$app/Contents/MacOS/roostd
reported=$("$roostd" --version 2>&1 | head -n 1)
case $reported in
    "roostd $version ("*) echo "ok:   roostd --version reports $version" ;;
    *)
        echo "FAIL: roostd --version is '$reported', not 'roostd $version (...'"
        failed=1
        ;;
esac
if [ -n "$dmg" ]; then
    want=roost-$version-macos-$(uname -m).dmg
    if [ "$(basename "$dmg")" = "$want" ]; then
        echo "ok:   the .dmg is called $want"
    else
        echo "FAIL: the .dmg is called $(basename "$dmg"), not $want"
        failed=1
    fi
fi
exit "$failed"
