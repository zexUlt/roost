#!/usr/bin/env bash
# Holds tools/bundle_version.sh, the version check of tools/check_bundle.sh and
# of the name of the .dmg of tools/package_macos.sh, to a table of bundles:
# stamped stable, stamped beta, unstamped (a build by hand) and a bundle of
# before RoostVersion existed. Each bundle is a directory with an Info.plist and
# a roostd that answers --version.
#
# Usage: tools/bundle_version_test.sh
set -uo pipefail

check="$(cd "$(dirname "$0")" && pwd)/bundle_version.sh"
failures=0
arch=$(uname -m)

fail() {
    printf 'FAIL %s\n  want: %s\n  got:  %s\n' "$1" "$2" "$3"
    failures=$((failures + 1))
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# make_app <name> <short> <bundle version> <RoostVersion, or - for none> <roostd version>
make_app() {
    local app=$work/$1/roost.app
    mkdir -p "$app/Contents/MacOS"
    python3 -I - "$app/Contents/Info.plist" "$2" "$3" "$4" <<'PY'
import plistlib, sys
path, short, bundle, full = sys.argv[1:]
info = {"CFBundleShortVersionString": short, "CFBundleVersion": bundle}
if full != "-":
    info["RoostVersion"] = full
with open(path, "wb") as f:
    plistlib.dump(info, f)
PY
    printf '#!/bin/sh\necho "roostd %s (libghostty-vt 1.2.3)"\n' "$5" > "$app/Contents/MacOS/roostd"
    chmod +x "$app/Contents/MacOS/roostd"
    echo "$app"
}

# expect_version <name> <app> <version>
expect_version() {
    local got
    got=$("$check" "$2" 2>&1)
    [ "$got" = "$3" ] || fail "$1" "$3" "$got"
}

# expect_check <name> <ok|bad> <app> [<dmg file name>]
expect_check() {
    local name=$1 want=$2 app=$3 dmg=${4:+$work/$4} got status
    got=$("$check" --check "$app" ${dmg:+"$dmg"} 2>&1)
    status=$?
    if [ "$want" = ok ] && { [ "$status" -ne 0 ] || grep -q '^FAIL' <<<"$got"; }; then
        fail "$name" "ok" "status $status: $got"
    elif [ "$want" = bad ] && { [ "$status" -ne 1 ] || ! grep -q '^FAIL' <<<"$got"; }; then
        fail "$name" "FAIL, status 1" "status $status: $got"
    fi
}

stable=$(make_app stable 0.8.1 20261130.2105 0.8.1 0.8.1)
beta=$(make_app beta 0.8.1 20261130.2105 0.8.1-beta.20261130.2105 0.8.1-beta.20261130.2105)
byhand=$(make_app byhand 0.8.0 0.8.0 0.8.0 0.8.0)
old=$(make_app old 0.7.2 0.7.2 - 0.7.2)

# The version is RoostVersion, else the short version; the stamp is no part.
expect_version "stamped stable" "$stable" 0.8.1
expect_version "stamped beta" "$beta" 0.8.1-beta.20261130.2105
expect_version "a build by hand" "$byhand" 0.8.0
expect_version "a bundle without RoostVersion" "$old" 0.7.2

expect_check "stamped stable" ok "$stable" "roost-0.8.1-macos-$arch.dmg"
expect_check "stamped beta" ok "$beta" "roost-0.8.1-beta.20261130.2105-macos-$arch.dmg"
expect_check "a build by hand" ok "$byhand" "roost-0.8.0-macos-$arch.dmg"
expect_check "a bundle without RoostVersion" ok "$old" "roost-0.7.2-macos-$arch.dmg"
expect_check "no .dmg" ok "$beta"

# What the check is for: each of the three has to agree.
expect_check "a beta named by its short version" bad "$beta" "roost-0.8.1-macos-$arch.dmg"
expect_check "a beta named by its stamp" bad "$beta" "roost-0.8.1-beta.20261130.2106-macos-$arch.dmg"
expect_check "a stable named as a beta" bad "$stable" "roost-0.8.1-beta.20261130.2105-macos-$arch.dmg"
expect_check "another architecture" bad "$stable" "roost-0.8.1-macos-nope.dmg"
expect_check "roostd of a stable in a beta bundle" bad \
    "$(make_app mixed 0.8.1 20261130.2105 0.8.1-beta.20261130.2105 0.8.1)"
expect_check "roostd of a beta in a stable bundle" bad \
    "$(make_app mixed2 0.8.1 20261130.2105 0.8.1 0.8.1-beta.20261130.2105)"

# A version that is neither shape is no version.
for bad in 0.8 0.8.1-beta 0.8.1-beta.1.2 0.8.1-rc.20261130.2105 v0.8.1; do
    if "$check" "$(make_app "garbage$bad" 0.8.1 1 "$bad" x)" >/dev/null 2>&1; then
        fail "RoostVersion '$bad'" "exit status 1" "exit status 0"
    fi
done
if "$check" "$work/no-such.app" >/dev/null 2>&1; then
    fail "not a bundle" "exit status 1" "exit status 0"
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "ok"
