#!/usr/bin/env bash
# The native fixtures of the package checks (docs/design/11-build.md), built the
# way a plugin author builds: from the extracted SDK archive of the release
# (tools/package_sdk.sh), not from the build tree of roost.
#   native-ok   (tests/sdk/projects/fixtures): C on roost/plugin.h. On init it
#               writes the document of its plugin, so that
#               <ROOST_CONFIG>/native-ok.json is there once the window has
#               loaded it. Needs no Qt.
#   native-qml  (tests/sdk/projects/qml, with --qml): C++ on roost/plugin.hpp
#               and a QML module with a C++ type, against the Qt in
#               CMAKE_PREFIX_PATH or Qt6_DIR (the CI Qt of the macOS job).
#               Installed, not just built: the install is what makes the Qt
#               dependencies of the library @rpath on macOS (#415), as a
#               third-party plugin ships.
# Each plugin directory (plugin.json and lib/) is put under <out dir>/ as
# <out dir>/<id>/, which is a directory of $ROOST_CONFIG/plugins.
#
# Usage: tools/package_native_fixtures.sh <roost-sdk-*.tar.gz> <out dir> [--qml]
set -euo pipefail

usage="usage: tools/package_native_fixtures.sh <roost-sdk-*.tar.gz> <out dir> [--qml]"
archive=${1:?$usage}
out=${2:?$usage}
qml=0
case ${3:-} in
    "") ;;
    --qml) qml=1 ;;
    *)
        echo "$usage" >&2
        exit 2
        ;;
esac
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
[ -f "$archive" ] || { echo "FAIL: $archive is not a file" >&2; exit 1; }
archive=$(cd "$(dirname "$archive")" && pwd -P)/$(basename "$archive")
mkdir -p "$out"
out=$(cd "$out" && pwd -P)
work=$out/work
rm -rf "$work"
mkdir -p "$work/sdk"

tar -xzf "$archive" -C "$work/sdk"
prefix=$(echo "$work"/sdk/roost-sdk-*)
[ -d "$prefix" ] || { echo "FAIL: no roost-sdk-* directory in $archive" >&2; exit 1; }

# The three FIXTURES_* values only go to manifests of plugins that are not built
# here.
cmake -S "$root/tests/sdk/projects/fixtures" -B "$work/fixtures" \
    -DCMAKE_PREFIX_PATH="$prefix" -DFIXTURES_OTHER_MAJOR_SDK=1.0 \
    -DFIXTURES_NEWER_MINOR_SDK=0.9 -DFIXTURES_NEWER_QT=9.0
cmake --build "$work/fixtures" --target native_ok
rm -rf "$out/native-ok"
cp -R "$work/fixtures/native-ok" "$out/native-ok"

if [ "$qml" -eq 1 ]; then
    qt_prefix=${QT_ROOT_DIR:-}
    if [ -z "${Qt6_DIR:-}" ] && [ -z "$qt_prefix" ]; then
        echo "FAIL: --qml needs a Qt: Qt6_DIR or QT_ROOT_DIR" >&2
        exit 1
    fi
    qt_args=()
    [ -n "${Qt6_DIR:-}" ] && qt_args+=("-DQt6_DIR=$Qt6_DIR")
    cmake -S "$root/tests/sdk/projects/qml" -B "$work/qml" \
        -DCMAKE_PREFIX_PATH="$prefix${qt_prefix:+;$qt_prefix}" ${qt_args[@]+"${qt_args[@]}"}
    cmake --build "$work/qml" --target native_qml
    cmake --install "$work/qml" --prefix "$work/qml-install" --component roost-plugin
    rm -rf "$out/native-qml"
    cp -R "$work/qml-install/roost-plugins/native-qml" "$out/native-qml"
fi

rm -rf "$work"
echo "native fixtures in $out:"
ls "$out"
