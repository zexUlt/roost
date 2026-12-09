#!/bin/sh
d="$GH_FAKE_DIR"
if [ "$1 $2" != "pr view" ] || [ "$4" != "--json" ]; then
    echo "unexpected: $*" >&2
    exit 64
fi
# The pull request is told by the number at the end of its url.
b="${3##*/}"
# The pid of a hanging gh is written before the log line: a test that sees the
# line finds the pid.
if [ -e "$d/hang.$b" ]; then
    echo $$ > "$d/hang.pid"
fi
echo "+$b $5" >> "$d/gh.log"
if [ -e "$d/hang.$b" ]; then
    exec sleep 600
fi
# Held until the test removes hold.<n> (at most 30 s, so that none is left behind).
i=0
while [ -e "$d/hold.$b" ] && [ $i -lt 600 ]; do
    sleep 0.05
    i=$((i + 1))
done
# Long enough for a second run of the same pull request to overlap with this one.
sleep 0.2
if [ -e "$d/pr.$b.json" ]; then
    cat "$d/pr.$b.json"
    code=0
elif [ -e "$d/fail.$b" ]; then
    cat "$d/fail.$b" >&2
    code=4
else
    echo "Could not resolve to a PullRequest with the number of $b" >&2
    code=1
fi
echo "-$b" >> "$d/gh.log"
exit $code
