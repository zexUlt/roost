#!/usr/bin/env bash
# The ABI gate of the SDK (design.md §11): abidiff between the library with
# the public types of roost/plugin.h built from HEAD and from the last sdk-v*
# tag. Appending a member to a struct is suppressed (sdk/abi/abidiff.suppr).
# In 0.x a difference is only reported; a script error fails.
#
# tests/gates/sdk_abi/ holds one tiny library per case. The self-test proves
# the gate on them: a member inserted in the middle is reported, an appended
# one is not. A gate that only reported would also pass a script whose
# suppression covers everything, and one that only stayed silent would pass a
# script that never looks.
#
# Usage: tools/check_sdk_abi.sh [self-test|compare]   (both by default)
# Needs abidiff (Linux, package abigail-tools), cmake and a C compiler; the
# base tag needs git history and tags (actions/checkout fetch-depth: 0).
# The scratch directory (mktemp -d, under $TMPDIR) is left behind: the CI
# runner is thrown away, and the git worktree of the base is removed.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
suppr=$root/sdk/abi/abidiff.suppr
fixtures=$root/tests/gates/sdk_abi

work=$(mktemp -d)
cleanup() {
    git -C "$root" worktree remove --force "$work/base" 2>/dev/null || true
    git -C "$root" worktree prune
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

self_test() {
    local failed=0 base middle appended status
    base=$(build_fixture base)
    middle=$(build_fixture middle)
    appended=$(build_fixture appended)

    status=0
    diff_libs "$base" "$middle" "$work/middle.txt" || status=$?
    if [ "$status" -eq 0 ]; then
        echo "FAIL middle: a member inserted in the middle is not reported"
        failed=1
    else
        echo "ok middle: the member inserted in the middle is reported (status $status)"
    fi

    status=0
    diff_libs "$base" "$appended" "$work/appended.txt" || status=$?
    if [ "$status" -ne 0 ]; then
        echo "FAIL appended: an appended member is reported (status $status):"
        sed 's/^/    /' "$work/appended.txt"
        failed=1
    else
        echo "ok appended: the appended member is silent"
    fi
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
    tag=$(git -C "$root" describe --tags --abbrev=0 --match 'sdk-v*' 2>/dev/null) || tag=""
    if [ -z "$tag" ]; then
        echo "no sdk-v* tag: nothing to compare"
        return 0
    fi

    git -C "$root" worktree add --detach "$work/base" "$tag" >/dev/null 2>&1 || {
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
