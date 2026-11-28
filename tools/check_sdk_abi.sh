#!/usr/bin/env bash
# The ABI gate of the SDK (design.md §11): abidiff between the library with
# the public types of roost/plugin.h built from HEAD and from the last sdk-v*
# tag. Appending a member to a struct is filtered out of the report (see
# only_appends).
# In 0.x a difference is only reported; a script error fails.
#
# tests/gates/sdk_abi/ holds one tiny library per case. The self-test proves
# the gate on them: a member appended to a struct is silent, every other change
# is reported, also one made together with an append (a retyped or removed
# member, a member inserted in the middle, a changed function pointer, a
# changed exported function). A gate that only reported would also pass a
# script whose filter covers everything, and one that only stayed silent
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

# only_appends <report>: succeeds when the abidiff report holds nothing but
# members appended to structs. A suppression of libabigail
# (has_data_member_inserted_at = end) hides the whole type, so a retyped
# member or a changed function pointer next to an appended member would go
# unseen; the report is filtered here instead. Every line of the report must
# be a known header (summaries of changed functions, the path down to a
# struct: pointed-to types, typedefs, parameters, return type), the size
# change of the struct, or the insertion of a data member whose offset is not
# below the old size of that struct. Any other line (a data member change or
# removal, a type that changed, an added or removed function, a direct
# change of a function) makes the report a real change.
only_appends() {
    awk '
        { sub(/^ +/, "") }
        /^$/ { next }
        /^Functions changes summary: 0 Removed, [0-9]+ Changed, 0 Added function$/ { next }
        /^Variables changes summary: 0 Removed, [0-9]+ Changed, 0 Added variable$/ { next }
        /^[0-9]+ functions? with some indirect sub-type changes?:$/ { next }
        /^\[C\] .function .*. at .* has some indirect sub-type changes:$/ {
            if (blocks && !ins) empty = 1
            blocks++; ins = 0; next
        }
        /^return type changed:$/ { next }
        /^parameter [0-9]+ of type .* has sub-type changes:$/ { next }
        /^in pointed to type .*:$/ { next }
        /^in unqualified underlying type .* at .*:$/ { next }
        /^underlying type .struct [A-Za-z_0-9]+. at .* changed:$/ { old = ""; next }
        /^type size changed from [0-9]+ to [0-9]+ \(in bits\)$/ { old = $5 + 0; next }
        /^[0-9]+ data member insertions?:$/ { next }
        /^.[^,]*., at offset [0-9]+ \(in bits\) at .*$/ {
            match($0, /at offset [0-9]+/)
            if (old != "" && substr($0, RSTART + 10, RLENGTH - 10) + 0 >= old) { ins = 1; next }
        }
        { bad = 1; print "not an append: " $0 }
        # A changed function must show an appended member: abidiff may print a
        # function with no detail under it (void** to void*), and that is not
        # an append.
        END {
            if (!blocks || !ins || empty) { bad = 1; print "not an append: a change with no appended member" }
            exit bad
        }
    ' "$1"
}

# diff_libs <base.so> <head.so> <report>: returns the ABI change bits of
# abidiff, 0 when the report holds only appended members; the report is in a
# file.
diff_libs() {
    local status=0
    abidiff "$1" "$2" >"$3" 2>&1 || status=$?
    if [ $((status & abi_error)) -ne 0 ]; then
        echo "abidiff failed ($status):" >&2
        cat "$3" >&2
        exit 1
    fi
    status=$((status & ~abi_error))
    if [ "$status" -ne 0 ] && only_appends "$3" >/dev/null; then
        status=0
    fi
    return "$status"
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
        only_appends "$work/$1.txt" | sed 's/^/  /' || true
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
