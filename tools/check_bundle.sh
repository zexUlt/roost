#!/usr/bin/env bash
# The macOS bundle stands on its own (design.md §11): every Mach-O in
# it names only libraries of the bundle (@rpath, @executable_path,
# @loader_path) or of the system, the notifications library links
# UserNotifications and the window does not, the QML
# modules the window and the plugins import are deployed, the licences are in
# it, the signature verifies (with the hardened runtime and the entitlements),
# and the bundled window starts the bundled roostd and shows the sessions.
#
# With --certificate the package is expected to be signed with the certificate
# packaging/macos/roost-signing.crt: every Mach-O carries it, and the
# designated requirement of roost.app names the bundle id and the certificate,
# not a hash of this build. Without the flag (an ad-hoc package) the signer is
# not checked.
#
# The version is one: Info.plist, the bundled roostd and the name of the .dmg
# say the same (tools/bundle_version.sh).
#
# With a .dmg as the second argument the image is checked too: it verifies, it
# holds roost.app (whose signature verifies), the link to /Applications and the
# licences. It is mounted read-only, with no browse and no Finder, at a
# temporary mount point, and detached on every way out.
#
# The smoke runs in a temporary directory with its own HOME, socket and
# config, a $SHELL that does not exist (never the login shell of whoever runs
# this) and a fake `claude` (never the real one). It leaves the roostd it
# started running, as the window does, and kills that roostd and the fake
# attach by pid at the end.
#
# The window of that smoke lists every library it loads (DYLD_PRINT_LIBRARIES):
# QtCore is one image and it is the bundle's, and the built-in native library of
# notifications is loaded from the bundle. With --native-qml <plugin dir> (the
# native-qml of tools/package_native_fixtures.sh, built against the Qt of this
# machine, installed as an author ships it) the plugin is put into the plugins
# of the config as well: the window loads its library and the library writes its
# document, and still no second QtCore is loaded (#415: a library whose Qt
# install name is not @rpath would bring the Qt of this machine with it).
#
# Usage: tools/check_bundle.sh <roost.app> [<roost.dmg>] [--certificate] [--native-qml <plugin dir>]
set -uo pipefail

usage="usage: tools/check_bundle.sh <roost.app> [<roost.dmg>] [--certificate] [--native-qml <plugin dir>]"
app=${1:?$usage}
shift
dmg=
native_qml=
certificate=
while [ $# -gt 0 ]; do
    case $1 in
        --certificate)
            certificate=$(cd "$(dirname "$0")/.." && pwd -P)/packaging/macos/roost-signing.crt
            ;;
        --native-qml)
            native_qml=${2:?$usage}
            shift
            ;;
        *)
            if [ -n "$dmg" ]; then
                echo "$usage" >&2
                exit 2
            fi
            dmg=$1
            ;;
    esac
    shift
done
if [ -n "$native_qml" ] && [ ! -f "$native_qml/plugin.json" ]; then
    echo "FAIL: $native_qml is not a plugin directory (no plugin.json)"
    exit 1
fi
if [ ! -d "$app/Contents" ]; then
    echo "FAIL: $app is not an application bundle"
    exit 1
fi
app=$(cd "$app" && pwd -P)
root=$(cd "$(dirname "$0")/.." && pwd -P)
failed=0

fail() {
    echo "FAIL: $*"
    failed=1
}

work=
mnt=
roostd_pid=
window_pid=

detach_dmg() {
    if [ -n "$mnt" ]; then
        # Only the mount this script made, at its own mount point.
        if hdiutil detach -quiet "$mnt" 2>/dev/null ||
            { sleep 2 && hdiutil detach -quiet -force "$mnt" 2>/dev/null; }; then
            rmdir "$mnt" 2>/dev/null
            mnt=
        else
            echo "FAIL: could not detach $mnt" >&2
            failed=1
        fi
    fi
}

# shellcheck disable=SC2329  # runs from the trap
cleanup() {
    if [ -n "$window_pid" ]; then
        kill "$window_pid" 2>/dev/null
    fi
    local pid
    # The roostd the window started, its children (the plugin backends) and
    # the fake attach: found by the pid files, not by name.
    if [ -n "$roostd_pid" ]; then
        for pid in $(pgrep -P "$roostd_pid" 2>/dev/null) "$roostd_pid"; do
            kill "$pid" 2>/dev/null
        done
    fi
    if [ -n "$work" ] && [ -s "$work/bin/attach.pid" ]; then
        kill "$(cat "$work/bin/attach.pid")" 2>/dev/null
    fi
    detach_dmg
    if [ -n "$work" ]; then
        rm -rf "$work"
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# The way dyld resolves a dependency of $1 named $2, given the run paths $3
# of $1: @loader_path is the directory of $1, @executable_path is
# Contents/MacOS, @rpath is each run path in turn (a run path may itself start
# with @loader_path or @executable_path). dyld also tries the run paths of the
# executable that started the load (a Homebrew dylib names @rpath/libwebp but
# carries only @loader_path/../lib, and finds it through the run path of the
# executable): $3 is followed by those of the executables of the bundle,
# already resolved. Succeeds when one of the resulting paths exists and,
# symlinks resolved, lies inside the bundle.
expand_path() {
    case $2 in
        @loader_path/*) printf '%s\n' "$(dirname "$1")/${2#@loader_path/}" ;;
        @executable_path/*) printf '%s\n' "$app/Contents/MacOS/${2#@executable_path/}" ;;
        *) printf '%s\n' "$2" ;;
    esac
}

in_bundle() {
    local dir
    [ -e "$1" ] || return 1
    dir=$(cd "$(dirname "$1")" 2>/dev/null && pwd -P) || return 1
    case $dir/ in
        "$app"/*) return 0 ;;
        *) return 1 ;;
    esac
}

resolve_in_bundle() {
    local file=$1 dep=$2 runpaths=$3 candidate runpath
    case $dep in
        @rpath/*)
            while IFS= read -r runpath; do
                [ -n "$runpath" ] || continue
                candidate=$(expand_path "$file" "$runpath")/${dep#@rpath/}
                if in_bundle "$candidate"; then
                    return 0
                fi
            done <<<"$runpaths"
            return 1
            ;;
        *) in_bundle "$(expand_path "$file" "$dep")" ;;
    esac
}

# ---------------------------------------------------------------------------
# Every Mach-O names only the bundle and the system.

exe_runpaths=
while IFS= read -r -d '' exe; do
    if file -b "$exe" | grep -q '^Mach-O'; then
        while IFS= read -r runpath; do
            [ -n "$runpath" ] || continue
            exe_runpaths+=$(expand_path "$exe" "$runpath")$'\n'
        done < <(otool -l "$exe" | awk '/cmd LC_RPATH/ {r = 1} r && $1 == "path" {print $2; r = 0}')
    fi
done < <(find "$app/Contents/MacOS" -type f -print0)

macho=$(find "$app" -type f -print0 | xargs -0 file |
    sed -n 's/: *Mach-O .*//p')
if [ -z "$macho" ]; then
    fail "no Mach-O file in $app"
fi

count=0
while IFS= read -r file; do
    [ -n "$file" ] || continue
    count=$((count + 1))
    rel=${file#"$app"/}

    # The install name of a dylib is the first of the lines of `otool -L`
    # after its name, and is not a dependency; `otool -D` tells which line it
    # is. (A Qt of Homebrew leaves absolute install names on the frameworks it
    # copies; nothing depends on them once the dependents name @rpath.)
    id=$(otool -D "$file" | sed -n '2p')
    deps=$(otool -L "$file" | sed -n '2,$p' | awk '{print $1}')
    runpaths=$(otool -l "$file" | awk '/cmd LC_RPATH/ {r = 1} r && $1 == "path" {print $2; r = 0}')
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        # A bundle (a Qt plugin) lists its own path where a dylib lists its
        # install name.
        if [ "$dep" = "$id" ] || [ "$dep" = "$file" ]; then
            continue
        fi
        case $dep in
            /usr/lib/* | /System/Library/*) ;;
            @executable_path/* | @loader_path/* | @rpath/*)
                if ! resolve_in_bundle "$file" "$dep" "$runpaths"$'\n'"$exe_runpaths"; then
                    fail "$rel needs $dep, which is not in the bundle"
                fi
                ;;
            *) fail "$rel names $dep" ;;
        esac
    done <<<"$deps"
    # A run path outside the bundle would let a machine with Qt installed
    # load that one when the bundle's own copy is missing.
    while IFS= read -r runpath; do
        [ -n "$runpath" ] || continue
        case $runpath in
            @executable_path/* | @loader_path/* | @rpath/*) ;;
            *) fail "$rel has the run path $runpath" ;;
        esac
    done <<<"$runpaths"
done <<<"$macho"
echo "ok:   $count Mach-O files name only the bundle and the system"

# ---------------------------------------------------------------------------
# What the window and the plugins import, and the licences. Fusion is the
# Controls style of the window (roost::SelectControlsStyle) and Basic its base;
# macdeployqt copies the whole QtQuick/Controls module the QML imports, styles
# included, and this is where a Qt that stops doing so is caught.

for path in Contents/Resources/qml/QtCore/qmldir \
    Contents/Resources/qml/QtQuick/Controls \
    Contents/Resources/qml/QtQuick/Controls/Fusion/qmldir \
    Contents/Resources/qml/QtQuick/Controls/Fusion/impl/qmldir \
    Contents/Resources/qml/QtQuick/Controls/Fusion/libqtquickcontrols2fusionstyleplugin.dylib \
    Contents/Resources/qml/QtQuick/Controls/Fusion/impl/libqtquickcontrols2fusionstyleimplplugin.dylib \
    Contents/Resources/qml/QtQuick/Controls/Basic/qmldir \
    Contents/Resources/qml/QtQuick/Layouts \
    Contents/PlugIns/imageformats/libqsvg.dylib \
    Contents/PlugIns/tls/libqsecuretransportbackend.dylib; do
    if [ -e "$app/$path" ]; then
        echo "ok:   $path"
    else
        fail "$path is not deployed"
    fi
done

# The native library of notifications: the code in Contents/PlugIns/roost (not
# in Resources: codesign) and, where native.library of the manifest says, a
# symlink in the plugin directory that leads to it (cmake/Install.cmake).
library=libnotifications.dylib
code=$app/Contents/PlugIns/roost/$library
link=$app/Contents/Resources/roost-plugins/notifications/lib/$library
if [ ! -f "$code" ] || [ -L "$code" ]; then
    fail "Contents/PlugIns/roost/$library is not a file"
elif [ ! -L "$link" ]; then
    fail "Contents/Resources/roost-plugins/notifications/lib/$library is not a symlink"
elif [ ! "$link" -ef "$code" ]; then
    fail "lib/$library of the notifications plugin does not lead to Contents/PlugIns/roost/$library"
else
    echo "ok:   notifications: $library in PlugIns/roost, linked from its plugin directory"
fi

# The desktop notifications (plugins/notifications/window/desktop_notifier_macos.mm)
# are the code of that library: it links UserNotifications, and the window does
# not (a build that moves the notifier back into the core, or drops it for the
# none one, would still pass every check above).
user_notifications='/System/Library/Frameworks/UserNotifications.framework/'
if [ -f "$code" ] && grep -q "$user_notifications" <(otool -L "$code"); then
    echo "ok:   $library links UserNotifications"
else
    fail "Contents/PlugIns/roost/$library does not link UserNotifications"
fi
if grep -q "$user_notifications" <(otool -L "$app/Contents/MacOS/roost"); then
    fail "Contents/MacOS/roost links UserNotifications: the notifier is the code of the plugin"
else
    echo "ok:   roost does not link UserNotifications"
fi

for name in LICENSE NOTICE THIRD_PARTY_LICENSES LGPL-3.0.txt GPL-3.0.txt; do
    if [ -s "$app/Contents/Resources/licenses/$name" ]; then
        echo "ok:   licenses/$name"
    else
        fail "Contents/Resources/licenses/$name is missing or empty"
    fi
done

# The plugin of Claude Code: roost-show is run as a program.
marketplace=$app/Contents/Resources/roost-plugins/claude/claude-marketplace/roost
if [ -x "$marketplace/bin/roost-show" ] && [ -s "$marketplace/skills/show/SKILL.md" ]; then
    echo "ok:   claude plugin: roost-show and its skill"
else
    fail "claude plugin: bin/roost-show (executable) or skills/show/SKILL.md is missing in $marketplace"
fi

# The scripts of the shell integration: a directory without the file a shell
# starts from would start zsh without the user's files, so roostd injects
# nothing then (src/roostd/shell_integration.cpp).
for file in zsh/.zshenv zsh/roost-integration.zsh bash/roost.bash \
    fish-xdg/fish/vendor_conf.d/roost-shell-integration.fish; do
    if [ -s "$app/Contents/Resources/shell-integration/$file" ]; then
        echo "ok:   shell-integration/$file"
    else
        fail "Contents/Resources/shell-integration/$file is missing or empty"
    fi
done

# ---------------------------------------------------------------------------
# The icon: the file Info.plist names is in Resources, and iconutil takes it
# apart into an iconset that has the largest picture (512x512@2x).

icon_name=$(plutil -extract CFBundleIconFile raw -o - "$app/Contents/Info.plist" 2>/dev/null)
if [ -z "$icon_name" ]; then
    fail "Info.plist has no CFBundleIconFile"
elif [ ! -s "$app/Contents/Resources/$icon_name.icns" ]; then
    fail "Contents/Resources/$icon_name.icns (CFBundleIconFile) is missing or empty"
else
    iconset_parent=$(mktemp -d "${TMPDIR:-/tmp}/roost-icon.XXXXXX") || exit 1
    if iconutil -c iconset -o "$iconset_parent/roost.iconset" "$app/Contents/Resources/$icon_name.icns" >/dev/null 2>&1 &&
        [ -s "$iconset_parent/roost.iconset/icon_512x512@2x.png" ]; then
        echo "ok:   $icon_name.icns parses and has 512x512@2x"
    else
        fail "$icon_name.icns does not parse with iconutil or has no icon_512x512@2x"
    fi
    rm -rf "$iconset_parent"
fi

# ---------------------------------------------------------------------------
# The signature.

if verify=$(codesign --verify --deep --strict --verbose=2 "$app" 2>&1); then
    echo "ok:   codesign --verify --deep --strict"
else
    printf '%s\n' "$verify" | sed 's/^/    /'
    fail "codesign does not verify $app"
fi

# The signer, when the caller expects the certificate of the repository.
if [ -n "$certificate" ]; then
    signer=$(mktemp -d "${TMPDIR:-/tmp}/roost-signer.XXXXXX") || exit 1
    openssl x509 -in "$certificate" -outform DER -out "$signer/expected"
    signer_ok=1
    while IFS= read -r file; do
        [ -n "$file" ] || continue
        rm -f "$signer"/found*
        codesign -d --extract-certificates="$signer/found" "$file" 2>/dev/null
        # found0 is the leaf; an ad-hoc signature has none.
        if ! cmp -s "$signer/expected" "$signer/found0"; then
            fail "${file#"$app"/} is not signed with packaging/macos/roost-signing.crt"
            signer_ok=0
        fi
    done <<<"$macho"
    rm -rf "$signer"
    if [ "$signer_ok" -eq 1 ]; then
        echo "ok:   every Mach-O is signed with packaging/macos/roost-signing.crt"
    fi
    # What macOS stores a permission with: the same for every version.
    hash=$(openssl x509 -in "$certificate" -noout -fingerprint -sha1 |
        sed 's/^.*=//; s/://g' | tr 'A-F' 'a-f')
    expected="designated => identifier \"io.github.zexult.roost\" and certificate leaf = H\"$hash\""
    requirement=$(codesign -d -r- "$app" 2>/dev/null)
    if [ "$requirement" = "$expected" ]; then
        echo "ok:   $requirement"
    else
        fail "the designated requirement of roost.app is [$requirement], expected [$expected]"
    fi
fi

# The hardened runtime and the entitlements (packaging/macos/roost.entitlements,
# design.md §12). Every Mach-O of the bundle (frameworks, dylibs, QML
# plugins, executables) is signed and carries the runtime flag. The app and
# each executable of Contents/MacOS (the window, roostd, the adapters: each its
# own process) carry exactly the one entitlement, set to true, which lets them
# load a library of another Team ID: the Qt frameworks of the bundle (no Team
# ID) and a native plugin. Another entitlement (the QML JIT's allow-jit, if
# a Qt ever needs it) is not given without a run that shows it is needed, so
# any other key fails here. Libraries carry none, and none is looked for there.
expected_entitlements=com.apple.security.cs.disable-library-validation
# The dots of the key are escaped: plutil reads them as a key path.
dot='\.'
entitlement_path=${expected_entitlements//./$dot}
hardened=1
has_runtime_flag() {
    local details
    # In a variable: grep -q ends early, and codesign would die of SIGPIPE
    # under pipefail.
    details=$(codesign -dv "$1" 2>&1) || return 1
    grep -q '^CodeDirectory .*flags=0x[0-9a-f]*([^)]*\<runtime\>' <<<"$details"
}

# The executables of Contents/MacOS. `file` goes into a variable, not into
# `| grep -q`: grep ending early would kill `file` with SIGPIPE under
# pipefail, and the executable would drop out of the list unnoticed.
signed=()
while IFS= read -r -d '' exe; do
    kind=$(file -b "$exe")
    if [[ $kind == Mach-O* ]]; then
        signed+=("$exe")
    fi
done < <(find "$app/Contents/MacOS" -type f -print0)
for name in roost roostd; do
    found=0
    for exe in "${signed[@]}"; do
        if [ "$exe" = "$app/Contents/MacOS/$name" ]; then
            found=1
        fi
    done
    if [ "$found" -eq 0 ]; then
        fail "Contents/MacOS/$name is not among the executables checked for the hardened runtime"
        hardened=0
    fi
done

# Every Mach-O of the bundle: signed, with the runtime flag.
macho_count=0
while IFS= read -r file; do
    [ -n "$file" ] || continue
    macho_count=$((macho_count + 1))
    if ! has_runtime_flag "$file"; then
        fail "${file#"$app"/} is not signed with the hardened runtime"
        hardened=0
    fi
done <<<"$macho"

# The entitlements: the app and the executables only.
for file in "$app" "${signed[@]}"; do
    rel=${file#"$app"}
    rel=${rel#/}
    entitlements=$(codesign -d --entitlements :- "$file" 2>/dev/null)
    keys=$(plutil -p - <<<"$entitlements" 2>/dev/null |
        sed -n 's/^ *"\(.*\)" => .*/\1/p' | sort)
    if [ "$keys" != "$expected_entitlements" ]; then
        fail "${rel:-roost.app} has the entitlements [$(printf '%s' "$keys" | tr '\n' ' ')], expected [$expected_entitlements]"
        hardened=0
        continue
    fi
    value=$(plutil -extract "$entitlement_path" raw -o - - <<<"$entitlements" 2>/dev/null)
    if [ "$value" != true ]; then
        fail "${rel:-roost.app} has $expected_entitlements set to [$value], expected true"
        hardened=0
    fi
done
if [ "$hardened" -eq 1 ]; then
    echo "ok:   hardened runtime on $macho_count Mach-O files; only disable-library-validation (true) on roost.app and ${#signed[@]} executables of Contents/MacOS"
fi

# ---------------------------------------------------------------------------
# The version: Info.plist (RoostVersion, else the short version), what the
# bundled roostd reports and the name of the .dmg are one version, release or
# beta (tools/bundle_version.sh).

if ! "$root/tools/bundle_version.sh" --check "$app" ${dmg:+"$dmg"}; then
    failed=1
fi

# ---------------------------------------------------------------------------
# The .dmg.

if [ -n "$dmg" ]; then
    if [ ! -f "$dmg" ]; then
        fail "$dmg is not a file"
    elif ! hdiutil verify -quiet "$dmg" >/dev/null 2>&1; then
        fail "hdiutil verify does not accept $dmg"
    else
        echo "ok:   hdiutil verify"
        mnt=$(mktemp -d "${TMPDIR:-/tmp}/roost-dmg.XXXXXX") || exit 1
        if ! hdiutil attach -readonly -nobrowse -noautoopen -quiet \
            -mountpoint "$mnt" "$dmg" >/dev/null 2>&1; then
            fail "hdiutil attach of $dmg failed"
            rmdir "$mnt" 2>/dev/null
            mnt=
        else
            if [ -d "$mnt/roost.app/Contents" ]; then
                echo "ok:   dmg: roost.app"
                if verify=$(codesign --verify --deep --strict --verbose=2 "$mnt/roost.app" 2>&1); then
                    echo "ok:   dmg: codesign --verify --deep --strict"
                else
                    printf '%s\n' "$verify" | sed 's/^/    /'
                    fail "codesign does not verify roost.app in $dmg"
                fi
            else
                fail "$dmg has no roost.app"
            fi
            if [ -L "$mnt/Applications" ] && [ "$(readlink "$mnt/Applications")" = /Applications ]; then
                echo "ok:   dmg: Applications -> /Applications"
            else
                fail "$dmg has no Applications link to /Applications"
            fi
            for name in LICENSE NOTICE THIRD_PARTY_LICENSES LGPL-3.0.txt GPL-3.0.txt; do
                if [ -s "$mnt/Licenses/$name" ]; then
                    echo "ok:   dmg: Licenses/$name"
                else
                    fail "Licenses/$name is missing or empty in $dmg"
                fi
            done
            detach_dmg
        fi
    fi
fi

# ---------------------------------------------------------------------------
# The window starts the roostd of the bundle.

work=$(mktemp -d "${TMPDIR:-/tmp}/roost-bundle.XXXXXX") || exit 1

# The directory of the socket must be private: roostd takes over only that.
mkdir -p "$work/run" "$work/home" "$work/bin" "$work/config"
chmod 700 "$work/run"
cat >"$work/bin/claude" <<'EOF'
#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents) cat "$dir/agents.json" ;;
attach) echo $$ > "$dir/attach.pid.new" && mv "$dir/attach.pid.new" "$dir/attach.pid"; exec sleep 600 ;;
*) exit 2 ;;
esac
EOF
chmod 755 "$work/bin/claude"
cp "$root/tests/fixtures/claude_agents.json" "$work/bin/agents.json"
# The store document of the sessions plugin with one session opened, so that
# the window attaches to it.
printf '%s' '{"version":1,"view":{"opened":"claude/bg-0a1b2c3d"}}' \
    >"$work/config/sessions.json"
if [ -n "$native_qml" ]; then
    mkdir -p "$work/config/plugins"
    cp -R "$native_qml" "$work/config/plugins/native-qml"
fi

# DYLD_PRINT_LIBRARIES works on the hardened window because of
# disable-library-validation in its entitlements.
env -i \
    DYLD_PRINT_LIBRARIES=1 \
    HOME="$work/home" \
    TMPDIR="$work/" \
    PATH="$work/bin:/usr/bin:/bin" \
    SHELL="$work/no-such-shell" \
    ROOST_SOCKET="$work/run/roostd.sock" \
    ROOST_CONFIG="$work/config" \
    QT_QPA_PLATFORM=offscreen \
    QML_DISABLE_DISK_CACHE=1 \
    "$app/Contents/MacOS/roost" --smoke-sessions \
    >"$work/window.out" 2>&1 </dev/null &
window_pid=$!
window_pid_seen=$window_pid  # window_pid is cleared when the window ends

# The mode gives up by itself after 20 s; the loop is for a window that hangs.
status=
for _ in $(seq 1 600); do
    if ! kill -0 "$window_pid" 2>/dev/null; then
        wait "$window_pid"
        status=$?
        window_pid=
        break
    fi
    sleep 0.2
done

# Who holds the socket: the first line of the lock file is the pid.
if [ -s "$work/run/roostd.sock.lock" ]; then
    roostd_pid=$(head -n 1 "$work/run/roostd.sock.lock" | tr -dc '0-9')
fi

if [ -z "$status" ]; then
    fail "roost --smoke-sessions did not end in 2 minutes"
    sed 's/^/    /' "$work/window.out"
elif [ "$status" -ne 0 ]; then
    fail "roost --smoke-sessions exited with $status"
    sed 's/^/    /' "$work/window.out"
else
    echo "ok:   roost --smoke-sessions"
fi

# The libraries the window loaded, by dyld: one `dyld[<pid>]: <path>` line each.
# A check that saw no QtCore of the bundle saw nothing. Only the lines of the
# window's own pid: roostd and the adapters inherit the variable and print too.
loaded_by_window=$(sed -n "s/^dyld\\[$window_pid_seen\\]: //p" "$work/window.out")
window_qt=$(printf '%s\n' "$loaded_by_window" | grep -E '/Qt[A-Za-z0-9]*(\.framework/| |$)|libQt' || true)
outside=$(printf '%s\n' "$window_qt" | grep -vF "$app/" | grep -v '^$' || true)
core_images=$(printf '%s\n' "$window_qt" | grep -cE '/QtCore$' || true)
if [ -n "$outside" ]; then
    fail "the window loaded Qt from outside the bundle:"
    printf '%s\n' "$outside" | sed 's/^/    /'
elif [ "$core_images" -ne 1 ] || ! printf '%s\n' "$window_qt" | grep -F "$app/" | grep -qE '/QtCore$'; then
    fail "the window loaded $core_images images of QtCore, expected one, the bundle's"
    printf '%s\n' "$window_qt" | grep -E '/QtCore$' | sed 's/^/    /'
else
    echo "ok:   the window loaded one QtCore, the bundle's, and no Qt from outside it"
fi
# The built-in native library: the window opened it from the bundle.
if printf '%s\n' "$loaded_by_window" | grep -F "$app/" | grep -qE '/libnotifications\.dylib$'; then
    echo "ok:   the window loaded libnotifications from the bundle"
else
    fail "the window did not load libnotifications from the bundle"
fi
if [ -n "$native_qml" ]; then
    if printf '%s\n' "$loaded_by_window" | grep -qE "/config/plugins/native-qml/.*/libnative-qml\.dylib\$"; then
        echo "ok:   the window loaded the library of native-qml"
    else
        fail "the window did not load the library of native-qml"
    fi
    # roostd writes the store file when the library's init has called store.set;
    # it outlives the window, so it may come a moment after the window's exit.
    for _ in $(seq 1 100); do
        grep -q stateAddress "$work/config/native-qml.json" 2>/dev/null && break
        sleep 0.2
    done
    if grep -q stateAddress "$work/config/native-qml.json" 2>/dev/null; then
        echo "ok:   native-qml: its init wrote native-qml.json"
    else
        fail "native-qml.json did not appear in 20 s: the library did not run its init"
    fi
fi

if [ -z "$roostd_pid" ] || ! kill -0 "$roostd_pid" 2>/dev/null; then
    fail "the window left no roostd running"
else
    command=$(ps -o command= -p "$roostd_pid")
    case $command in
        "$app/Contents/MacOS/roostd"*)
            echo "ok:   roostd $roostd_pid is $app/Contents/MacOS/roostd"
            ;;
        *) fail "the roostd that runs is not the bundled one: $command" ;;
    esac
    # Qt that this roostd has loaded comes from the bundle, and it has loaded
    # QtCore from there (an empty answer of lsof is a failure, not a pass).
    # -Fn: one `n<path>` line per file, so that a path with spaces is whole.
    loaded=$(lsof -Fn -p "$roostd_pid" 2>/dev/null | sed -n 's/^n//p')
    qt=$(printf '%s\n' "$loaded" | grep -iE '/Qt[A-Za-z]*(\.framework/|$)|libQt' || true)
    outside=$(printf '%s\n' "$qt" | grep -vF "$app/" | grep -v '^$' || true)
    if [ -n "$outside" ]; then
        fail "roostd loaded Qt from outside the bundle:"
        printf '%s\n' "$outside" | sed 's/^/    /'
    elif printf '%s\n' "$qt" | grep -F "$app/" | grep -qE '/QtCore(\.framework/|$)'; then
        echo "ok:   roostd loaded QtCore from the bundle and no Qt from outside it"
    else
        fail "roostd has no QtCore from $app/ loaded (lsof saw $(printf '%s\n' "$loaded" | grep -c .) files)"
    fi
fi

if [ ! -s "$work/bin/attach.pid" ]; then
    fail "the fake claude was never attached: the bundled backend did not run it"
else
    echo "ok:   the bundled claude-adapter ran the fake claude"
fi

exit "$failed"
