#!/usr/bin/env bash
# The ABI gate of the SDK (design.md §11): abidiff between the library with
# the public types of roost/plugin.h built from HEAD and from the last sdk-v*
# tag. Appending a member to a struct is suppressed (sdk/abi/abidiff.suppr).
# In 0.x a difference is only reported; a script error fails.
#
# tests/gates/sdk_abi/ holds one tiny library per case. The self-test proves
# the gate on them: a member appended to a struct is silent, every other change
# is reported, also one made together with an append (a retyped or removed
# member, a member inserted in the middle, a changed function pointer, a
# changed exported function). A gate that only reported would also pass a
# script whose suppression covers everything, and one that only stayed silent
# would pass a script that never looks. The self-test also checks that every
# public struct and roost_plugin_*_fn typedef of roost/plugin.h has its line in
# sdk/abi/abi_surface.c: a type the surface does not reach is not compared.
#
# Usage: tools/check_sdk_abi.sh [self-test|compare]   (both by default)
# Needs abidiff (Linux, package abigail-tools), cmake and a C compiler; the
# base tag needs git history and tags (actions/checkout fetch-depth: 0).
# The scratch directory (mktemp -d, under $TMPDIR) and the git worktree of the
# base are removed on exit.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
suppr=$root/sdk/abi/abidiff.suppr
fixtures=$root/tests/gates/sdk_abi
header=$root/sdk/include/roost/plugin.h
surface=$root/sdk/abi/abi_surface.c

work=$(mktemp -d)
cleanup() {
    git -C "$root" worktree remove --force "$work/base" 2>/dev/null || true
    git -C "$root" worktree prune
    rm -rf "$work"
}
trap cleanup EXIT

# abidiff exit status is a bit set: 1 error, 2 usage error, 4 ABI change,
# 8 incompatible ABI change. Bits 1 and 2 are the script's error.
abi_error=3

# diff_libs <base.so> <head.so> <report>: returns the ABI change bits of
# abidiff, the report is in a file.
diff_libs() {
    local status=0
    abidiff --suppressions "$suppr" "$1" "$2" >"$3" 2>&1 || status=$?
    if [ $((status & abi_error)) -ne 0 ]; then
        echo "abidiff failed ($status):" >&2
        cat "$3" >&2
        exit 1
    fi
    return $((status & ~abi_error))
}

# build_fixture <case>: prints the path of the library.
build_fixture() {
    if ! { cmake -S "$fixtures" -B "$work/fx_$1" -DFIXTURE="$1" &&
        cmake --build "$work/fx_$1"; } >"$work/fx_$1.log" 2>&1; then
        echo "fixture $1 does not build:" >&2
        cat "$work/fx_$1.log" >&2
        exit 1
    fi
    echo "$work/fx_$1/libroost_sdk_abi.so"
}

# check_surface: every public struct and roost_plugin_*_fn typedef of the
# header has its ROOST_ABI_SURFACE line in abi_surface.c.
check_surface() {
    local names name failed=0
    names=$(sed -n -E \
        -e 's/^(typedef )?struct ([a-z_0-9]+) \{.*/\2/p' \
        -e 's/^typedef .*\(\*(roost_plugin_[a-z_0-9]+_fn)\).*/\1/p' "$header")
    if [ -z "$names" ]; then
        echo "FAIL surface: no public type found in $header"
        return 1
    fi
    for name in $names; do
        if grep -Eq "^ROOST_ABI_SURFACE(_FN)?\\($name\\)" "$surface"; then
            echo "ok surface: $name"
        else
            echo "FAIL surface: $name of roost/plugin.h has no ROOST_ABI_SURFACE line in sdk/abi/abi_surface.c"
            failed=1
        fi
    done
    return "$failed"
}

# expect <case> <reported|silent> <description>: compares the fixture with
# base and checks that the gate reports the change (or not).
expect() {
    local lib status=0
    lib=$(build_fixture "$1")
    diff_libs "$base_lib" "$lib" "$work/$1.txt" || status=$?
    if [ "$2" = reported ] && [ "$status" -ne 0 ]; then
        echo "ok $1: $3: reported (abidiff status $status)"
        sed 's/^/    /' "$work/$1.txt"
    elif [ "$2" = silent ] && [ "$status" -eq 0 ]; then
        echo "ok $1: $3: silent (abidiff status 0)"
    else
        echo "FAIL $1: $3: expected $2, abidiff status $status"
        sed 's/^/    /' "$work/$1.txt"
        echo "  without the suppression:"
        abidiff "$base_lib" "$lib" | sed 's/^/    /' || true
        return 1
    fi
}

self_test() {
    local failed=0
    base_lib=$(build_fixture base)

    check_surface || failed=1
    expect appended silent "a member appended to a struct" || failed=1
    expect middle reported "a member inserted in the middle" || failed=1
    expect append_retype reported "a member retyped, same size, and a member appended" || failed=1
    expect append_remove reported "a member removed and members appended" || failed=1
    expect middle_append reported "a member inserted in the middle and one appended" || failed=1
    expect append_fnptr reported "a function pointer member changed and a member appended" || failed=1
    expect fn_signature reported "an exported function changed its signature" || failed=1
    return "$failed"
}

# build_sdk <sdk dir> <build dir>: prints the path of the library.
build_sdk() {
    if ! { cmake -S "$1" -B "$2" -DROOST_SDK_ABI_SURFACE=ON &&
        cmake --build "$2"; } >"$2.log" 2>&1; then
        echo "the SDK surface in $1 does not build:" >&2
        cat "$2.log" >&2
        exit 1
    fi
    echo "$2/libroost_sdk_abi.so"
}

compare() {
    local tag
    if [ "$(git -C "$root" rev-parse --is-shallow-repository)" = true ]; then
        echo "shallow clone: the sdk-v* tags are not there, fetch the history (actions/checkout fetch-depth: 0)" >&2
        exit 1
    fi
    tag=$(git -C "$root" describe --tags --abbrev=0 --match 'sdk-v*' 2>/dev/null) || tag=""
    if [ -z "$tag" ]; then
        echo "no sdk-v* tag: nothing to compare"
        return 0
    fi

    git -C "$root" worktree add --detach "$work/base" "$tag" >/dev/null || {
        echo "cannot check out $tag" >&2
        exit 1
    }
    if [ ! -f "$work/base/sdk/abi/abi_surface.c" ]; then
        echo "$tag has no sdk/abi/abi_surface.c: nothing to compare"
        return 0
    fi

    local base head status=0
    base=$(build_sdk "$work/base/sdk" "$work/base_build")
    head=$(build_sdk "$root/sdk" "$work/head_build")
    diff_libs "$base" "$head" "$work/report.txt" || status=$?

    if [ "$status" -eq 0 ]; then
        echo "SDK ABI: no difference from $tag"
        return 0
    fi
    echo "SDK ABI differs from $tag (abidiff status $status; 0.x only reports):"
    cat "$work/report.txt"
    if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
        {
            echo "### SDK ABI differs from \`$tag\`"
            echo '```'
            cat "$work/report.txt"
            echo '```'
        } >>"$GITHUB_STEP_SUMMARY"
    fi
    return 0
}

case "${1:-all}" in
    self-test) self_test ;;
    compare) compare ;;
    all)
        self_test
        compare
        ;;
    *)
        echo "usage: tools/check_sdk_abi.sh [self-test|compare]" >&2
        exit 2
        ;;
esac
