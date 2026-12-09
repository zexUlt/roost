#!/usr/bin/env bash
# Probe, step 3 of zexUlt/roost#415: the packaged roost.app re-signed inside
# out (as tools/package_macos.sh signs it) with the hardened runtime, with and
# without the entitlements disable-library-validation and allow-jit: does
# `roost --smoke-sessions` still pass (the Qt frameworks signed ad hoc, the
# QML JIT)? The window runs in the isolated tree tools/package_smoke.sh makes
# (a temporary HOME, socket and config, a fake claude); roostd, which the
# window starts, and the fake attach are killed by pid at the end. Reports,
# asserts nothing: the exit status is 0 unless the .dmg could not be opened.
#
#   env: PROBE_QPA  the platform plugins to run the window on (default "offscreen",
#                   a runner with a login session: "offscreen cocoa")
#
# Usage: tests/probes/plugin_load/app.sh <roost.dmg> <out dir>
set -uo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
root=$(cd "$here/../../.." && pwd -P)
dmg=${1:?usage: tests/probes/plugin_load/app.sh <roost.dmg> <out dir>}
out=${2:?usage: tests/probes/plugin_load/app.sh <roost.dmg> <out dir>}
mkdir -p "$out"
out=$(cd "$out" && pwd -P)
table=$out/table.md
: >"$table"
say() { printf '%s\n' "$*" | tee -a "$table"; }

mnt=
# shellcheck disable=SC2329  # runs from the trap
cleanup() {
    if [ -n "$mnt" ]; then
        hdiutil detach -quiet "$mnt" 2>/dev/null || hdiutil detach -quiet -force "$mnt" 2>/dev/null
    fi
}
trap cleanup EXIT

is_macho() { file -b "$1" | grep -q '^Mach-O'; }

# resign <app> <entitlements file or -> <runtime: 1|0>: inside out, as
# tools/package_macos.sh does, with the hardened runtime when asked. The
# entitlements go to the executables of Contents/MacOS and to the app.
resign() {
    local app=$1 ent=$2 runtime=$3 file framework
    local contents=$app/Contents
    local base=(codesign --force --sign - --timestamp=none)
    [ "$runtime" = 1 ] && base+=(--options runtime)
    sign() { "${base[@]}" "$@" 2>&1 | { grep -v 'replacing existing signature' || true; }; }
    sign_exe() {
        if [ "$ent" != - ]; then sign --entitlements "$ent" "$1"; else sign "$1"; fi
    }
    while IFS= read -r -d '' file; do
        case $file in
            *.framework/*) continue ;;
        esac
        if [ "$file" != "$contents/MacOS/roost" ] && is_macho "$file"; then
            case $file in
                "$contents"/MacOS/*) sign_exe "$file" ;;
                *) sign "$file" ;;
            esac
        fi
    done < <(find "$app" -type f -not -path '*/Contents/Frameworks/*' -print0)
    for framework in "$contents"/Frameworks/*.framework; do
        [ -d "$framework" ] && sign "$framework"
    done
    while IFS= read -r -d '' file; do
        is_macho "$file" && sign "$file"
    done < <(find "$contents/Frameworks" -maxdepth 1 -type f -print0)
    sign_exe "$app"
}

# make_env <dir>: as tools/package_smoke.sh does.
make_env() {
    local dir=$1
    mkdir -p "$dir/run" "$dir/home" "$dir/bin" "$dir/config"
    chmod 700 "$dir/run"
    cp "$root/tests/fixtures/claude_agents.json" "$dir/bin/agents.json"
    cat >"$dir/bin/claude" <<'FAKE'
#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents) cat "$dir/agents.json" ;;
attach) echo $$ >> "$dir/attach.all"; echo $$ > "$dir/attach.pid.new" && mv "$dir/attach.pid.new" "$dir/attach.pid"; exec sleep 600 ;;
*) exit 2 ;;
esac
FAKE
    chmod 755 "$dir/bin/claude"
    printf '%s' '{"version":1,"view":{"opened":"claude/bg-0a1b2c3d"}}' >"$dir/config/sessions.json"
}

# smoke <app> <qpa> <dir>: roost --smoke-sessions, at most two minutes; prints
# a line of outcome and leaves nothing running.
smoke() {
    local app=$1 qpa=$2 dir=$3 pid status daemon note attach
    make_env "$dir"
    env -i "HOME=$dir/home" "CFFIXED_USER_HOME=$dir/home" "TMPDIR=$dir/" \
        "PATH=$dir/bin:/usr/bin:/bin" "SHELL=$dir/no-such-shell" \
        "ROOST_SOCKET=$dir/run/roostd.sock" "ROOST_CONFIG=$dir/config" \
        "ROOST_CLAUDE_JOBS_DIR=$dir/jobs" \
        "QT_QPA_PLATFORM=$qpa" "QML_DISABLE_DISK_CACHE=1" \
        "$app/Contents/MacOS/roost" --smoke-sessions >"$dir/window.out" 2>&1 </dev/null &
    pid=$!
    for _ in $(seq 1 600); do
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.2
    done
    if kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null
        status=hung
        wait "$pid" 2>/dev/null
    else
        wait "$pid"
        status=$?
    fi
    daemon=
    [ -s "$dir/run/roostd.sock.lock" ] && daemon=$(head -n 1 "$dir/run/roostd.sock.lock" | tr -dc '0-9')
    if [ -n "$daemon" ] && kill -0 "$daemon" 2>/dev/null; then
        note="roostd $daemon alive after the window ($(ps -o command= -p "$daemon" | cut -c1-80))"
        kill "$daemon" 2>/dev/null
    else
        note="no roostd alive after the window"
    fi
    if [ -s "$dir/bin/attach.all" ]; then
        while read -r attach; do
            case $attach in '' | *[!0-9]*) ;; *) kill "$attach" 2>/dev/null ;; esac
        done <"$dir/bin/attach.all"
    fi
    if [ "$status" = hung ]; then
        echo "hung (no exit in 2 minutes); $note"
    elif [ "$status" -eq 0 ]; then
        echo "passes (exit 0); $note"
    elif [ "$status" -gt 128 ]; then
        echo "killed by SIG$(kill -l $((status - 128))); $note"
    else
        echo "exit $status; $note"
    fi
}

mnt=$(mktemp -d "$out/dmg.XXXXXX") || exit 1
hdiutil attach -readonly -nobrowse -noautoopen -quiet -mountpoint "$mnt" "$dmg" >/dev/null 2>&1 || {
    echo "hdiutil attach of $dmg failed" >&2
    exit 1
}
[ -d "$mnt/roost.app/Contents" ] || { echo "$dmg has no roost.app" >&2; exit 1; }

cat >"$out/dlv.entitlements" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>com.apple.security.cs.disable-library-validation</key><true/>
</dict></plist>
PLIST
cat >"$out/jit.entitlements" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>com.apple.security.cs.allow-jit</key><true/>
</dict></plist>
PLIST
cat >"$out/dlv-jit.entitlements" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>com.apple.security.cs.disable-library-validation</key><true/>
<key>com.apple.security.cs.allow-jit</key><true/>
</dict></plist>
PLIST

say "Machine: $(sw_vers -productName) $(sw_vers -productVersion) ($(sw_vers -buildVersion)), $(uname -m)"
say "Xcode: $(xcodebuild -version 2>/dev/null | tr '\n' ' ')| the app: $(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$mnt/roost.app/Contents/Info.plist") from $(basename "$dmg")"
say ""
say "| Signature of roost.app | window | roost --smoke-sessions |"
say "|---|---|---|"
for variant in \
    "as shipped (ad hoc, no runtime)|0|-" \
    "runtime|1|-" \
    "runtime + disable-library-validation|1|$out/dlv.entitlements" \
    "runtime + allow-jit|1|$out/jit.entitlements" \
    "runtime + disable-library-validation + allow-jit|1|$out/dlv-jit.entitlements"; do
    label=${variant%%|*}
    rest=${variant#*|}
    runtime=${rest%%|*}
    ent=${rest#*|}
    slug=$(printf '%s' "$label" | tr -c 'A-Za-z0-9' '-' | cut -c1-40)
    work=$out/$slug
    mkdir -p "$work"
    ditto "$mnt/roost.app" "$work/roost.app" || exit 1
    resign "$work/roost.app" "$ent" "$runtime"
    verify=$(codesign --verify --deep --strict "$work/roost.app" 2>&1 | head -n 1)
    flags=$(codesign -dvv "$work/roost.app" 2>&1 | sed -n 's/.*flags=\(0x[0-9a-f]*([^)]*)\).*/\1/p')
    for qpa in ${PROBE_QPA:-offscreen}; do
        say "| $label (flags $flags${verify:+; verify: $verify}) | $qpa | $(smoke "$work/roost.app" "$qpa" "$work/$qpa") |"
    done
    if [ "$ent" != - ]; then
        say "<!-- entitlements of roostd: $(codesign -d --entitlements - "$work/roost.app/Contents/MacOS/roostd" 2>&1 | grep -o 'com.apple.security[a-z.-]*' | tr '\n' ' ') -->"
    fi
    # The copy of the app is not needed once the row is in.
    rm -rf "$work/roost.app"
done
exit 0
