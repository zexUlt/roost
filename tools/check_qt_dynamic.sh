#!/usr/bin/env bash
# Qt is linked dynamically (design.md §10): LGPLv3 lets the user replace the Qt
# libraries, and a static Qt would take that away. Each binary must load every
# Qt module it uses as a shared library; a statically linked module would not
# appear in the list of libraries the binary loads.
#
# The gate checks itself (design/20-code.md): `self-test` runs it on fake build
# trees of tests/gates/qt_dynamic/, one per case, with a fake `otool` / `ldd`
# that prints the file it is given. The clean case passes and prints every
# check; each other case fails with the binary and the module named. A pattern
# that matched every line, or a list of binaries that checked nothing, would
# pass the real tree and not this.
#
# Usage: tools/check_qt_dynamic.sh build/dev
#        tools/check_qt_dynamic.sh self-test
set -uo pipefail

self_test() {
    local root fixtures work os
    root=$(cd "$(dirname "$0")/.." && pwd)
    fixtures=$root/tests/gates/qt_dynamic
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT

    # The binary is a text file with the list of libraries it "loads". A fake
    # `uname` per system makes one run cover both: the checked modules differ.
    mkdir "$work/bin" "$work/darwin" "$work/linux"
    printf '#!/bin/sh\necho Darwin\n' >"$work/darwin/uname"
    printf '#!/bin/sh\necho Linux\n' >"$work/linux/uname"
    chmod +x "$work/darwin/uname" "$work/linux/uname"
    # shellcheck disable=SC2016  # the fake commands expand their own arguments
    printf '#!/bin/sh\ncat "$2"\n' >"$work/bin/otool"
    # shellcheck disable=SC2016
    printf '#!/bin/sh\ncat "$1"\n' >"$work/bin/ldd"
    chmod +x "$work/bin/otool" "$work/bin/ldd"

    local failed=0

    # check <case> <expected exit: pass|fail> [omitted binary] -- [text]...
    check() {
        local name=$1 expect=$2 omit=$3
        shift 3
        local tree=$work/$os-$name${omit//\//_} libs=$fixtures/$name/$os.txt
        local lib=libnotifications.dylib
        [ "$os" = linux ] && lib=libnotifications.so
        [ "$omit" = notifications_lib ] && omit=roost-plugins/notifications/lib/$lib
        local binary
        mkdir -p "$tree/bin" "$tree/roost-plugins/notifications/lib"
        for binary in bin/roost bin/roostd bin/ghostty_formatter_test \
            "roost-plugins/notifications/lib/$lib"; do
            [ "$binary" = "$omit" ] && continue
            cp "$libs" "$tree/$binary"
            chmod +x "$tree/$binary"
        done

        local output status=0
        output=$(PATH="$work/$os:$work/bin:$PATH" bash "$0" "$tree" 2>&1) || status=$?
        if [ "$expect" = pass ] && [ "$status" -ne 0 ]; then
            echo "FAIL $os $name: the gate failed, it should pass:"
            printf '%s\n' "$output" | sed 's/^/    /'
            failed=1
            return
        fi
        if [ "$expect" = fail ] && [ "$status" -eq 0 ]; then
            echo "FAIL $os $name: the gate passed, it should fail"
            failed=1
            return
        fi
        local text
        for text in "$@"; do
            if ! grep -qF -- "$text" <<<"$output"; then
                echo "FAIL $os $name: output lacks \"$text\":"
                printf '%s\n' "$output" | sed 's/^/    /'
                failed=1
                return
            fi
        done
        echo "ok $os $name${omit:+ without $omit}"
    }

    for os in darwin linux; do
        check clean pass "" \
            "ok:   roost loads QtQuick dynamically" \
            "ok:   roostd loads QtCore dynamically" \
            "ok:   ghostty_formatter_test loads QtTest dynamically"
        check missing_quick fail "" \
            "FAIL: roost does not load QtQuick dynamically"
        # QtQuickControls2 is not QtQuick.
        check quick_controls_only fail "" \
            "FAIL: roost does not load QtQuick dynamically"
        check missing_gui fail "" \
            "FAIL: roost does not load QtGui dynamically"
        check missing_qml fail "" \
            "FAIL: roost does not load QtQml dynamically"
        check missing_test fail "" \
            "FAIL: ghostty_formatter_test does not load QtTest dynamically"
        check static_qt fail "" \
            "FAIL: roost does not load QtCore dynamically" \
            "FAIL: roostd does not load QtCore dynamically" \
            "FAIL: roost-plugins/notifications/lib/"
        check clean fail bin/roostd "roostd was not built"
        check clean fail notifications_lib "libnotifications"
        # QtDBus is the plugin library's on Linux only.
        if [ "$os" = linux ]; then
            check missing_dbus fail "" \
                "FAIL: roost-plugins/notifications/lib/libnotifications.so does not load QtDBus dynamically"
        else
            check missing_dbus pass ""
        fi
    done
    exit "$failed"
}

if [ "${1:-}" = self-test ]; then
    self_test
fi

build=${1:?usage: tools/check_qt_dynamic.sh <build dir>|self-test}
failed=0

# <binary> is a file of bin/, or a path below the build directory (a library).
check() {
    local binary=$1
    shift
    local path=$build/bin/$binary
    if [[ $binary == */* ]]; then
        path=$build/$binary
    fi
    if [ ! -x "$path" ]; then
        echo "FAIL: $path was not built"
        failed=1
        return
    fi

    local libs
    case $(uname -s) in
        Darwin) libs=$(otool -L "$path") ;;
        *) libs=$(ldd "$path") ;;
    esac

    local module
    for module in "$@"; do
        # QtCore.framework on macOS, libQt6Core.so.6 on Linux.
        if grep -qE "Qt${module}\.framework|libQt6${module}\.so" <<<"$libs"; then
            echo "ok:   $binary loads Qt$module dynamically"
        else
            echo "FAIL: $binary does not load Qt$module dynamically:"
            printf '%s\n' "$libs" | sed 's/^/    /'
            failed=1
        fi
    done
}

check roost Core Gui Qml Quick
# The desktop notifications of Linux go over QtDBus
# (plugins/notifications/window/desktop_notifier_linux.cpp), which is the
# library of the notifications plugin's to load, not the window's.
case $(uname -s) in
    Linux) check roost-plugins/notifications/lib/libnotifications.so Core DBus ;;
    *) check roost-plugins/notifications/lib/libnotifications.dylib Core ;;
esac
check roostd Core
check ghostty_formatter_test Core Test

exit "$failed"
