#!/usr/bin/env bash
# The gate of the Qt Test quarantine (.claude/rules/tests.md): a case in a
# tests/**/BLACKLIST file has the link to its "Flaky:" issue on the comment line
# right above its [section], and the case exists in a source of that directory
# (a renamed or deleted case would leave a dead entry, and a typo would
# quarantine nothing). The file is read by every test binary of its directory, by
# the name of the function.
#
# Usage: tools/check_blacklists.sh
set -uo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
failed=0

while IFS= read -r file; do
    dir=$(dirname "$file")
    prev=
    while IFS= read -r line || [ -n "$line" ]; do
        if [[ $line =~ ^\[([A-Za-z0-9_]+)(:[^]]*)?\]$ ]]; then
            name=${BASH_REMATCH[1]}
            if ! [[ $prev =~ ^#.*github\.com/zexUlt/roost/issues/[0-9]+ ]]; then
                echo "$file: [$name] has no issue link in the comment above it" >&2
                failed=1
            fi
            if ! grep -q -E "::${name}\(" "$dir"/*.cpp; then
                echo "$file: no case $name in the sources of $dir" >&2
                failed=1
            fi
        fi
        [ -n "$line" ] && prev=$line
    done <"$file"
done < <(find "$root/tests" -name BLACKLIST -type f | sort)

exit $failed
