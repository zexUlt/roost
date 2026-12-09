#!/bin/sh
d="$GH_FAKE_DIR"
if [ "$1 $2" != "pr view" ] || [ "$4" != "--json" ]; then
    echo "unexpected: $*" >&2
    exit 64
fi
b="$3"
echo "+$b $PWD $5" >> "$d/gh.log"
if [ -e "$d/hang.$b" ]; then
    echo $$ > "$d/hang.pid"
    exec sleep 600
fi
# Long enough for a second run of the same branch to overlap with this one.
sleep 0.2
if [ -e "$d/pr.$b.json" ]; then
    cat "$d/pr.$b.json"
    code=0
elif [ -e "$d/fail.$b" ]; then
    cat "$d/fail.$b" >&2
    code=4
else
    echo "no pull requests found for branch \"$b\"" >&2
    code=1
fi
echo "-$b" >> "$d/gh.log"
exit $code
)