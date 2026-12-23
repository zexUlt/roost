#!/usr/bin/env bash
# The plan of a package.yml run: `key=value` lines for $GITHUB_OUTPUT, so that
# the job `changes` calls it and a person runs it locally against any commit.
#
# Outputs
#   needed   the packaging jobs run (true | false; always true: every event
#            that reaches the plan is packaged)
#   release  this run tags a release and makes its draft (true | false)
#   version  the version of the app of this run, empty when none is planned
#   patch    its patch, passed to the build as -DROOST_VERSION_PATCH
#   last     the newest v* tag reachable from HEAD (release runs; may be empty)
#
# Input, from the environment
#   EVENT    push | workflow_dispatch (github.event_name); schedule fails: there
#            is no night run, a release is made on demand
#   REF      github.ref: refs/tags/vX.Y.Z on a tag, refs/heads/trunk otherwise
#   RELEASE  the dispatch input `release` (true | false)
#   DRAFT    the dispatch input `draft_release` (true | false)
#   BETA     true for a beta build (ci.yml on a trunk push, beta.yml), default false
#   HEAD_REV the commit to plan for, default HEAD
#
# The rules
#   - A tag vX.Y.Z is the version: X.Y must be the MAJOR.MINOR of CMakeLists.txt,
#     the patch goes to the build. Always packaged.
#   - Only a dispatch with release=true plans a release: it is made when some
#     product change lies between the newest v* tag reachable from HEAD and
#     HEAD, and HEAD has no v* tag yet (no tag at all: made). A
#     product change is any file outside docs/, tests/, .claude/, .github/ and
#     *.md, and .github/workflows/package.yml (the Qt and zig versions live
#     there). Its version is MAJOR.MINOR of CMakeLists.txt (read from HEAD) and
#     the patch is one more than the highest patch among all the tags
#     vMAJOR.MINOR.* (0 if none). A release on an ancestor of a tag
#     vMAJOR.MINOR.* fails the plan: a run on an old commit must not tag a
#     higher patch on a commit before an existing tag. (A tag off the history
#     of HEAD, e.g. on a fix branch, is no obstacle.)
#   - A dispatch with draft_release=true (the dry run) plans that version and
#     the last tag (for the notes) too, makes no release. release and
#     draft_release together fail.
#   - BETA=true plans the version of a dry run, whatever the event: the one the
#     next release would get (the rule above: MAJOR.MINOR of CMakeLists.txt,
#     the highest patch of vMAJOR.MINOR.* plus one), with no ancestor check, no
#     `last` and no release. The build adds -beta.<stamp> (CMakeLists.txt).
#     BETA and RELEASE together fail, like RELEASE and DRAFT.
#   - Any other event is packaged, with no version planned (the patch is 0).
#
# Usage: EVENT=workflow_dispatch RELEASE=true tools/package_plan.sh
set -euo pipefail

event=${EVENT:?EVENT is required (push or workflow_dispatch)}
if [ "$event" = schedule ]; then
    echo "::error::EVENT=schedule: there is no night run, a release is made on demand: gh workflow run package.yml --ref trunk -f release=true" >&2
    exit 1
fi
ref=${REF:-refs/heads/trunk}
release_input=${RELEASE:-false}
draft_input=${DRAFT:-false}
beta_input=${BETA:-false}
head_rev=${HEAD_REV:-HEAD}

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
git_() { git -C "$root" "$@"; }

fail() {
    echo "::error::$*" >&2
    exit 1
}

head=$(git_ rev-parse "$head_rev^{commit}")

# What the project is called: the MAJOR.MINOR of CMakeLists.txt at $head.
cmake_version=$(git_ show "$head:CMakeLists.txt" |
    sed -n -E 's/^[[:space:]]*VERSION[[:space:]]+([0-9]+\.[0-9]+)\..*/\1/p' | head -n 1)
[ -n "$cmake_version" ] || fail "no VERSION MAJOR.MINOR.<patch> in CMakeLists.txt"
major=${cmake_version%.*}
minor=${cmake_version#*.}

needed=true
release=false
version=
patch=
last=

is_product_change() {
    # Succeeds when a file changed between $1 and $2 is not documentation, tests
    # or tooling of the repository. The workflow package.yml is a product file:
    # the Qt and zig versions of the packages live there. The list is read whole
    # first: `grep -q` stops at the first match, and under pipefail git, cut off
    # by SIGPIPE on a long list, would turn the match into a failure.
    local files
    files=$(git_ diff --no-renames --name-only "$1" "$2")
    [ -n "$files" ] || return 1
    grep -q -x '\.github/workflows/package\.yml' <<<"$files" ||
        grep -q -v -E '^(docs/|tests/|\.claude/|\.github/)|\.md$' <<<"$files"
}

plan_release_version() {
    # The highest patch of all the tags vMAJOR.MINOR.*, plus one; 0 without a tag.
    local highest=-1 tag n
    while IFS= read -r tag; do
        # A run on an old commit must not tag a higher patch on a commit before
        # an existing tag. A dry run makes no tag: not checked.
        if [ "$release" = true ] && git_ merge-base --is-ancestor "$head" "$tag^{commit}"; then
            fail "$head is before the tag $tag: no release of $major.$minor from a commit before it"
        fi
        n=${tag##*.}
        if [ "$n" -gt "$highest" ]; then highest=$n; fi
    done < <(git_ tag --list "v$major.$minor.*" | grep -E "^v$major\.$minor\.(0|[1-9][0-9]*)$" || true)
    patch=$((highest + 1))
    version="$major.$minor.$patch"
}

if [[ "$ref" == refs/tags/v* ]]; then
    tag=${ref#refs/tags/}
    [[ "$tag" =~ ^v([0-9]+)\.([0-9]+)\.(0|[1-9][0-9]*)$ ]] ||
        fail "the tag $tag is not vMAJOR.MINOR.PATCH"
    [ "${BASH_REMATCH[1]}.${BASH_REMATCH[2]}" = "$cmake_version" ] ||
        fail "the tag $tag is not of the version $cmake_version.x of CMakeLists.txt: raise the minor in a pull request first"
    patch=${BASH_REMATCH[3]}
    version="$major.$minor.$patch"
    echo "tag $tag: packaged, the version of the app is $version" >&2
else
    if [ "$release_input" = true ] && [ "$draft_input" = true ]; then
        fail "release and draft_release together: a release is real, a dry run is not"
    fi
    if [ "$beta_input" = true ] && [ "$release_input" = true ]; then
        fail "beta and release together: a beta is no release"
    fi
    wants_release=false
    if [ "$event" = workflow_dispatch ] && [ "$release_input" = true ]; then
        wants_release=true
        [ "$ref" = refs/heads/trunk ] || fail "a release is made on trunk only, this run is on $ref"
    fi

    # The newest tag before HEAD: the start of the notes of a release and of a
    # dry run.
    if [ "$wants_release" = true ] || [ "$draft_input" = true ]; then
        last=$(git_ describe --tags --abbrev=0 --match 'v[0-9]*' "$head" 2>/dev/null || true)
    fi

    if [ "$wants_release" = true ]; then
        if [ -z "$last" ]; then
            release=true
            why="no v* tag before $head"
        elif [ -n "$(git_ tag --points-at "$head" --list 'v[0-9]*')" ]; then
            why="$head has the tag $last already"
        elif is_product_change "$last" "$head"; then
            release=true
            why="a product change since $last"
        else
            why="no product change since $last"
        fi
        echo "release $release: $why" >&2
    fi

    # The version of a release, of a dry run (the version a release would make) and
    # of a beta.
    if [ "$release" = true ] || [ "$draft_input" = true ] || [ "$beta_input" = true ]; then
        plan_release_version
    fi

    echo "event $event: packaged" >&2
fi

printf 'needed=%s\nrelease=%s\nversion=%s\npatch=%s\nlast=%s\n' \
    "$needed" "$release" "$version" "$patch" "$last"
