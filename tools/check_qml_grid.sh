#!/usr/bin/env bash
# The QML 4-grid gate (docs/design/21-ui.md, "Сетка и отступы"): a gap, a margin
# or a padding of the QML of the window and of the plugins is a multiple of 4, and
# the steps 4 and 8 are written as the tokens Roost.theme.spaceSmall and
# Roost.theme.space.
#
# The rule. In every .qml file of the set of tools/check_qml_colors.sh
# (src/roost, plugins/<id>, templates/plugin-qml, templates/plugin-native,
# samples/<name>) a line is a violation if a property whose last name segment is
# "spacing", ends in "Spacing", "Margin", "Margins", "Padding" or is "padding" or "margins"
# gets a bare number that is none of
#   - a multiple of 4 other than 4 and 8 (0 too); 4 and 8 (-4, -8) are written
#     Roost.theme.spaceSmall and Roost.theme.space (-Roost.theme.space),
#   - 1 (a line) or 2 (the gap of the focus ring).
# Every property of a line counts (`Row { spacing: 8; leftPadding: 6 }`).
# A value that is not a bare number (Roost.theme.space, a sum, a ternary) is not
# looked at: the gate finds literals. An exception is a comment
#   // grid-exception: <the reason>
# on the same line, for every property of it; the reason must be there and names
# the place of 18-style.md or the glyph that the number is tied to.
# `grep -rn grid-exception` lists them all.
#
# tests/gates/qml_grid/ holds one tree per case, laid out like the repository:
# "clean" must pass, and every other case breaks the rule one way and must fail
# with its file named.
#
# Usage: tools/check_qml_grid.sh            the repository, then the cases
#        tools/check_qml_grid.sh <root>     only the tree at <root>
set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)

prop='([A-Za-z_][A-Za-z0-9_]*\.)*([A-Za-z0-9_]*(Margins?|Padding|Spacing)|padding|margins|spacing)'
# The number that may stay a literal: a multiple of 4 (last two digits) but not
# the single digits 4 and 8, which are tokens; 0, 1, 2.
grid='-?([0-9]*([02468][048]|[13579][26])|0|1|2)'
# One property that gets a bare number; a line may hold several of them.
end='[[:space:]]*([;}]|//|/\*|$)'
bare="(^|[^A-Za-z0-9_])${prop}[[:space:]]*:[[:space:]]*-?[0-9.]+${end}"
# A match of bare, as grep -no prints it, that is on the grid.
ok="^[0-9]+:([^A-Za-z0-9_])?${prop}[[:space:]]*:[[:space:]]*${grid}${end}\$"
# An exception gives its reason.
exception='grid-exception:[[:space:]]*[^[:space:]]'

scanned() {
    local base=$1 dir
    for dir in "$base/src/roost" "$base/templates/plugin-qml" \
        "$base/templates/plugin-native"; do
        [ -d "$dir" ] && find "$dir" -name '*.qml'
    done
    for dir in "$base"/plugins/* "$base"/samples/*; do
        [ -d "$dir" ] && find "$dir" -name '*.qml'
    done
    return 0
}

# violations <root>: the violating lines as file:line:text, relative to root.
violations() {
    local base=$1 file line text
    while IFS= read -r file; do
        # Every property on its own (a ";" ends one), then the lines that hold
        # an off-grid one.
        sed 's/;/; /g' "$file" | grep -noE "$bare" | grep -vE "$ok" |
            cut -d: -f1 | sort -un | while IFS= read -r line; do
            text=$(sed -n "${line}p" "$file")
            grep -qE "$exception" <<<"$text" ||
                printf '%s:%s:%s\n' "${file#"$base"/}" "$line" "$text"
        done
    done < <(scanned "$base" | sort)
    return 0
}

if [ $# -ge 1 ]; then
    found=$(violations "$1")
    if [ -n "$found" ]; then
        printf '%s\n' "$found"
        exit 1
    fi
    exit 0
fi

failed=0

if found=$(violations "$root") && [ -z "$found" ]; then
    echo "ok:   no off-grid gap, margin or padding in the QML of the repository"
else
    echo "FAIL: off-grid values in the QML of the repository; use a multiple of 4, Roost.theme.spaceSmall/space for 4 and 8, or a grid-exception comment:"
    printf '%s\n' "$found" | sed 's/^/    /'
    failed=1
fi

fixtures=$root/tests/gates/qml_grid

# check <case> <pass|fail> [expected file]
check() {
    local name=$1 expect=$2 file=${3:-} output status=0
    output=$("$0" "$fixtures/$name") || status=$?
    if [ "$expect" = pass ]; then
        if [ "$status" -ne 0 ]; then
            echo "FAIL: $name is on the grid and was rejected:"
            printf '%s\n' "$output" | sed 's/^/    /'
            failed=1
        else
            echo "ok:   $name passes"
        fi
    elif [ "$status" -eq 0 ]; then
        echo "FAIL: $name breaks the rule and passed"
        failed=1
    elif ! grep -qF "$file" <<<"$output"; then
        echo "FAIL: $name failed, but without naming $file:"
        printf '%s\n' "$output" | sed 's/^/    /'
        failed=1
    else
        echo "ok:   $name is rejected, naming $file"
    fi
}

check clean pass
check spacing_window fail src/roost/Spacing.qml
check margin_plugin fail plugins/demo/qml/Margin.qml
check padding_negative fail src/roost/Negative.qml
check decimal fail src/roost/Decimal.qml
check anchors_margin fail src/roost/Anchors.qml
check ends_in_four fail src/roost/Twenty.qml
check second_on_line fail src/roost/Inline.qml
check before_brace fail src/roost/Brace.qml
check no_reason fail src/roost/Reasonless.qml
check literal_eight fail src/roost/Eight.qml
check literal_four_negative fail plugins/demo/qml/Four.qml

exit "$failed"
