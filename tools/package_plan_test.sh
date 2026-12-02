#!/usr/bin/env bash
# Holds the version of a beta in tools/package_plan.sh (BETA=true) to a table, on
# a throwaway repository with the tags of each case: the patch is the one the
# next release would get, and a beta is no release. Also that a schedule event
# fails: a release is made on demand only.
#
# Usage: tools/package_plan_test.sh
set -uo pipefail

plan="$(cd "$(dirname "$0")" && pwd)/package_plan.sh"
failures=0

fail() {
    printf 'FAIL %s\n  want: %s\n  got:  %s\n' "$1" "$2" "$3"
    failures=$((failures + 1))
}

# A git hook running this test exports these, and they would point every git
# call below at the hook's repository.
unset GIT_DIR GIT_INDEX_FILE GIT_WORK_TREE
repo=$(mktemp -d)
trap 'rm -rf "$repo"' EXIT
git_() { git -C "$repo" -c user.name=t -c user.email=t@t -c commit.gpgsign=false "$@"; }

# The plan reads the repository its script lives in: a copy of the script.
mkdir -p "$repo/tools"
cp "$plan" "$repo/tools/package_plan.sh"
git_ init -q -b trunk
write_cmake() {
    # shellcheck disable=SC2016 # CMake's variable, not bash's
    printf 'project(roost\n    VERSION %s.%s\n)\n' "$1" '${ROOST_VERSION_PATCH}' > "$repo/CMakeLists.txt"
    git_ add -A && git_ commit -q -m "cmake $1"
}
write_cmake 0.8

# expect_beta <name> <version> <patch> <tags...>: the tags of the repository
# are exactly these; the plan of a beta on a trunk push answers this version.
expect_beta() {
    local name=$1 version=$2 patch=$3 tag got want
    shift 3
    for tag in $(git_ tag --list); do git_ tag -d "$tag" >/dev/null; done
    for tag in "$@"; do git_ tag "$tag"; done
    want=$(printf 'needed=true\nrelease=false\nversion=%s\npatch=%s\nlast=' "$version" "$patch")
    got=$(cd "$repo" && EVENT=push REF=refs/heads/trunk BETA=true tools/package_plan.sh 2>/dev/null)
    [ "$got" = "$want" ] || fail "$name" "$want" "$got"
}

expect_beta "no tag" 0.8.0 0
expect_beta "v0.8.0" 0.8.1 1 v0.8.0
expect_beta "the highest of three, of other minors too" 0.8.4 4 v0.8.0 v0.8.3 v0.7.9
expect_beta "a number, not a text: v0.8.10" 0.8.11 11 v0.8.9 v0.8.10
expect_beta "a tag that is no version is ignored" 0.8.1 1 v0.8.0 v0.8.x v0.8.01 nightly

# After a minor bump the tree fixes MAJOR.MINOR and only the patch comes from
# the tags: a 0.9 tree with 0.8 tags is 0.9.0, not 0.8.5.
write_cmake 0.9
expect_beta "a minor bump" 0.9.0 0 v0.8.0 v0.8.4
expect_beta "the bumped minor has its tag" 0.9.1 1 v0.8.4 v0.9.0

# A beta is no release.
for event in push workflow_dispatch; do
    if (cd "$repo" && EVENT=$event REF=refs/heads/trunk BETA=true RELEASE=true \
        tools/package_plan.sh >/dev/null 2>&1); then
        fail "BETA with RELEASE, $event" "exit status 1" "exit status 0"
    fi
done

# A beta plan reads no history: a commit before the newest tag is planned too
# (a release there fails: no tag higher than an existing one on an old commit).
git_ tag -f v0.9.1 >/dev/null
git_ commit -q --allow-empty -m later
expect_old() {
    local name=$1 want=$2 got
    shift 2
    got=$(cd "$repo" && env EVENT=push REF=refs/heads/trunk "$@" HEAD_REV=HEAD~1 tools/package_plan.sh 2>/dev/null | sed -n 's/^version=//p')
    [ "$got" = "$want" ] || fail "$name" "$want" "$got"
}
expect_old "a beta on a commit before the newest tag" 0.9.2 BETA=true

# There is no night run: a schedule event is no plan.
if (cd "$repo" && EVENT=schedule REF=refs/heads/trunk tools/package_plan.sh >/dev/null 2>&1); then
    fail "EVENT=schedule" "exit status 1" "exit status 0"
fi

if [ "$failures" -ne 0 ]; then
    echo "$failures case(s) failed" >&2
    exit 1
fi
echo "ok"
