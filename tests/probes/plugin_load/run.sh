#!/usr/bin/env bash
# Probe: how macOS and Linux load a plugin library into a packaged roost
# (zexUlt/roost#415). It builds a matrix of hosts and libraries, runs each
# cell and prints what it saw as a markdown table: a probe reports, it asserts
# nothing, so the exit status is 0 unless the probe itself could not be built.
# The facts are for the hardened runtime (#426), the Qt tier (#428) and the
# package smoke (#431).
#
# macOS: hosts signed ad hoc (as the shipped .app), with the hardened runtime,
# with the runtime plus disable-library-validation, with that plus allow-jit;
# libraries ad hoc, with no signature, quarantined, Qt libraries whose
# LC_RPATH points to a second copy of Qt, to the same one, to nothing. The
# cells that can raise a dialog of Gatekeeper or get the process killed (no
# signature, quarantine) run only with PROBE_RISKY=1: on a CI runner, never on
# somebody's Mac.
#   env: QT_ROOT_DIR   the Qt of the build (the directory with lib/QtCore.framework)
#        PROBE_RISKY   1 to run the risky cells
#        QT_ALT_ROOT_DIR  another version of Qt (optional): its cells are added
#
# Linux: a Qt library built against the distro's Qt 6 loaded into a host that
# has the libQt6Core of the AppImage; what the highest GLIBCXX_ of a library
# built by clang is against the libstdc++ of the machine and the AppImage's.
#   env: APPIMAGE_ROOT the AppImage unpacked with --appimage-extract (squashfs-root)
#        CXX           the compiler of the Qt library (default clang++-20, else clang++)
#
# Usage: tests/probes/plugin_load/run.sh <out dir>
set -uo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
out=${1:?usage: tests/probes/plugin_load/run.sh <out dir>}
mkdir -p "$out"
out=$(cd "$out" && pwd -P)
mkdir -p "$out/cells" "$out/shots"
table=$out/table.md
: >"$table"

say() { printf '%s\n' "$*" | tee -a "$table"; }

# run_cell <output file> <command>...: the command with a time limit of 30 s,
# by pid (the shell of a runner has no timeout). Sets cell_rc to the exit
# status, or "hung". A screenshot of a hung cell is taken only when $CI is set:
# on somebody's Mac the probe does not look at the screen.
cell_rc=
run_cell() {
    local file=$1 pid
    shift
    "$@" >"$file" 2>&1 </dev/null &
    pid=$!
    for _ in $(seq 1 150); do
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.2
    done
    if kill -0 "$pid" 2>/dev/null; then
        # A dialog of Gatekeeper that waits for a click looks like this.
        if [ "$(uname -s)" = Darwin ] && [ -n "${CI:-}" ]; then
            screencapture -x "$out/shots/$(basename "$file" .txt).png" 2>/dev/null
        fi
        kill -9 "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
        cell_rc=hung
        return
    fi
    wait "$pid"
    cell_rc=$?
}

# shorten <text>: the paths of this run by name, one line, at most 170 chars.
qt_a_real=
qt_b_real=
qt_c_real=
qt_d_real=
shorten() {
    local text
    text=$(printf '%s' "$1" | tr '\n|' '  ')
    [ -n "$qt_d_real" ] && text=${text//$qt_d_real/<qtD>/lib}
    [ -n "$qt_c_real" ] && text=${text//$qt_c_real/<qtC>/lib}
    [ -n "$qt_b_real" ] && text=${text//$qt_b_real/<qtB>/lib}
    [ -n "$qt_a_real" ] && text=${text//$qt_a_real/<qtA>/lib}
    text=${text//$out/<out>}
    printf '%.170s' "$text"
}

# reason <dlerror text>: the reason dyld gives, when it gives one ("not valid
# for use in process: ..."), else the text itself, shortened.
reason() {
    local why
    why=$(printf '%s' "$1" | tr '\n' ' ' |
        sed -n 's/.*\(not valid for use in process: .*\)/code signature \1/p' |
        sed 's/), .*/)/; s/)$//' | head -n 1)
    shorten "${why:-$1}"
}

# outcome <rc> <output file>: what the cell saw, in a line.
outcome() {
    local rc=$1 file=$2 call images host_qt
    if [ "$rc" = hung ]; then
        echo "hung: no exit in 30 s (a dialog? screenshot in the artifact)"
        return
    fi
    if [ "$rc" -gt 128 ]; then
        echo "process killed by SIG$(kill -l $((rc - 128))): $(reason "$(grep -v '^$' "$file" | head -n 3)")"
    elif grep -q '^dlopen: ok' "$file"; then
        call=$(sed -n 's/^call: //p' "$file")
        host_qt=$(sed -n 's/^host Qt: //p' "$file")
        images=$(grep '^images(' "$file" | tail -n 1 | sed 's/^images([^)]*): //')
        echo "loads; ${host_qt:+host Qt $host_qt; }call=\"$(shorten "$call")\"; QtCore images: $(shorten "$images")"
    elif grep -q '^dlopen: error' "$file"; then
        echo "dlopen error: $(reason "$(sed -n 's/^dlopen: error //p' "$file")")"
    else
        echo "host exit $rc before dlopen: $(reason "$(grep -v '^$' "$file" | head -n 3)")"
    fi
}

# cell <host label> <library label> <output name> <command>...
cell() {
    local host=$1 lib=$2 name=$3
    shift 3
    run_cell "$out/cells/$name.txt" "$@"
    say "| $host | $lib | $(outcome "$cell_rc" "$out/cells/$name.txt") |"
}

# die <text>: a probe that did not build what it says it builds is broken, not
# a result.
die() {
    echo "probe error: $*" >&2
    exit 1
}

# rpaths <mach-o>: the LC_RPATH paths, one per line.
rpaths() {
    otool -l "$1" | awk '/cmd LC_RPATH/ { f = 1 } f && $1 == "path" { print $2; f = 0 }'
}

# expect_rpath <mach-o> <path or empty>: exactly that LC_RPATH, or none.
expect_rpath() {
    local got
    got=$(rpaths "$1")
    [ "$got" = "$2" ] || die "$1: LC_RPATH is [$got], expected [$2]"
}

skipped() {
    say "| $1 | $2 | not run here: can raise a dialog or kill the process; CI only |"
}

# ---------------------------------------------------------------------------
# macOS

mac_probe() {
    local qt_root=${QT_ROOT_DIR:?QT_ROOT_DIR: the Qt of the build}
    local qt_lib=$qt_root/lib
    local ent_dlv=$out/dlv.entitlements ent_jit=$out/dlv-jit.entitlements
    local name flags host_dir

    # The Qt of the official installers names QtCore @rpath/...; Homebrew's Qt
    # names it by an absolute path, and then no LC_RPATH matters. A copy
    # renamed to @rpath keeps the probe meaningful on such a machine.
    local qt_note=
    if ! otool -D "$qt_lib/QtCore.framework/QtCore" | tail -n 1 | grep -q '^@rpath/'; then
        mkdir -p "$out/qtA/lib"
        ditto "$qt_lib/QtCore.framework" "$out/qtA/lib/QtCore.framework" || return 1
        install_name_tool -id @rpath/QtCore.framework/Versions/A/QtCore \
            "$out/qtA/lib/QtCore.framework/Versions/A/QtCore" || return 1
        codesign --force --sign - "$out/qtA/lib/QtCore.framework" 2>&1 | grep -v 'replacing existing' || true
        qt_lib=$out/qtA/lib
        qt_note=" (the install name of its QtCore is absolute: a copy renamed to @rpath/ is the Qt A of this run)"
    fi
    qt_a_real=$(realpath "$qt_lib")
    say "Machine: $(sw_vers -productName) $(sw_vers -productVersion) ($(sw_vers -buildVersion)), $(uname -m)"
    say "Xcode: $(xcodebuild -version 2>/dev/null | tr '\n' ' ' || true)(developer dir $(xcode-select -p)) | clang: $(clang --version | head -n 1)"
    say "Qt: $(qmake -query QT_VERSION 2>/dev/null || true) at $qt_root$qt_note"
    # Whether the machine enforces code signing at all: a runner is a VM.
    say "Enforcement: SIP $(csrutil status 2>&1 | head -n 1 | sed 's/.*: //'); boot-args \"$(nvram boot-args 2>&1 | sed 's/^boot-args[[:space:]]*//')\"; kern.hv_vmm_present=$(sysctl -n kern.hv_vmm_present 2>&1); AMFI: $(sysctl -n security.mac.amfi.allow_any_signature 2>&1 | head -n 1)"
    say ""

    cat >"$ent_dlv" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>com.apple.security.cs.disable-library-validation</key><true/>
</dict></plist>
PLIST
    cat >"$ent_jit" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>com.apple.security.cs.disable-library-validation</key><true/>
<key>com.apple.security.cs.allow-jit</key><true/>
</dict></plist>
PLIST

    # The second copy of Qt: the same version in another directory, as a
    # plugin that carries its own Qt would have it.
    mkdir -p "$out/qtB/lib"
    ditto "$qt_lib/QtCore.framework" "$out/qtB/lib/QtCore.framework" || return 1
    qt_b_real=$(realpath "$out/qtB/lib")

    # A second Qt whose QtCore has another install name, an absolute one as
    # Homebrew's: dyld takes images with different install names for
    # different libraries. Qt C is the same Qt (same version); Qt D is
    # another version (QT_ALT_ROOT_DIR, optional), once with an absolute
    # install name and once with the install name of the installers.
    mkdir -p "$out/qtC/lib"
    ditto "$qt_lib/QtCore.framework" "$out/qtC/lib/QtCore.framework" || return 1
    qt_c_real=$(realpath "$out/qtC/lib")
    install_name_tool -id "$qt_c_real/QtCore.framework/Versions/A/QtCore" \
        "$qt_c_real/QtCore.framework/Versions/A/QtCore" || return 1
    codesign --force --sign - "$qt_c_real/QtCore.framework" 2>&1 | grep -v 'replacing existing' || true
    local alt_lib=
    if [ -n "${QT_ALT_ROOT_DIR:-}" ]; then
        alt_lib=$QT_ALT_ROOT_DIR/lib
        mkdir -p "$out/qtD/lib"
        ditto "$alt_lib/QtCore.framework" "$out/qtD/lib/QtCore.framework" || return 1
        qt_d_real=$(realpath "$out/qtD/lib")
        install_name_tool -id "$qt_d_real/QtCore.framework/Versions/A/QtCore" \
            "$qt_d_real/QtCore.framework/Versions/A/QtCore" || return 1
        codesign --force --sign - "$qt_d_real/QtCore.framework" 2>&1 | grep -v 'replacing existing' || true
    fi

    # Hosts: unsigned builds first, signed per variant below.
    mkdir -p "$out/build"
    cc -O0 -I "$here" "$here/host.c" -o "$out/build/host" || return 1
    clang++ -std=c++20 -O0 -I "$here" "$here/qthost.cc" -o "$out/build/qthost" \
        -F "$qt_lib" -framework QtCore -Wl,-rpath,"$qt_lib" || return 1

    # Libraries. The linker signs ad hoc on arm64 by itself.
    local libs=$out/libs
    mkdir -p "$libs"
    cc -shared -O0 "$here/lib.c" -o "$libs/plain-linker.dylib" || return 1
    cp "$libs/plain-linker.dylib" "$libs/plain-adhoc.dylib"
    codesign --force --sign - "$libs/plain-adhoc.dylib" 2>&1 | grep -v 'replacing existing' || true
    cp "$libs/plain-linker.dylib" "$libs/plain-unsigned.dylib"
    codesign --remove-signature "$libs/plain-unsigned.dylib"
    cp "$libs/plain-linker.dylib" "$libs/plain-quarantine.dylib"
    xattr -w com.apple.quarantine "0083;$(printf '%x' "$(date +%s)");Safari;$(uuidgen)" \
        "$libs/plain-quarantine.dylib"
    local qtflags=(-std=c++23 -O0 -shared -F "$qt_lib" -framework QtCore)
    clang++ "${qtflags[@]}" "$here/qtlib.cc" -o "$libs/qt-rpath-qtB.dylib" \
        -Wl,-rpath,"$out/qtB/lib" || return 1
    clang++ "${qtflags[@]}" "$here/qtlib.cc" -o "$libs/qt-rpath-qtA.dylib" \
        -Wl,-rpath,"$qt_lib" || return 1
    clang++ "${qtflags[@]}" "$here/qtlib.cc" -o "$libs/qt-no-rpath.dylib" || return 1
    # Linked against Qt C: the library asks for QtCore by the absolute name.
    clang++ -std=c++23 -O0 -shared -F "$qt_c_real" -framework QtCore "$here/qtlib.cc" \
        -o "$libs/qt-other-name.dylib" || return 1
    if [ -n "$alt_lib" ]; then
        clang++ -std=c++23 -O0 -shared -F "$qt_d_real" -framework QtCore "$here/qtlib.cc" \
            -o "$libs/qt-other-version-other-name.dylib" || return 1
        clang++ -std=c++23 -O0 -shared -F "$alt_lib" -framework QtCore "$here/qtlib.cc" \
            -o "$libs/qt-other-version-same-name.dylib" -Wl,-rpath,"$alt_lib" || return 1
    fi

    # The libraries must be what their cells say they are.
    expect_rpath "$libs/qt-rpath-qtB.dylib" "$out/qtB/lib"
    expect_rpath "$libs/qt-rpath-qtA.dylib" "$qt_lib"
    expect_rpath "$libs/qt-no-rpath.dylib" ""
    expect_rpath "$libs/qt-other-name.dylib" ""
    otool -L "$libs/qt-other-name.dylib" | grep -q "$qt_c_real/QtCore.framework/Versions/A/QtCore" ||
        die "qt-other-name.dylib does not ask for the absolute install name of Qt C"

    say "Signatures of the libraries (codesign -dvv):"
    for name in plain-linker plain-adhoc plain-unsigned qt-no-rpath; do
        say "- $name: $(codesign -dvv "$libs/$name.dylib" 2>&1 | grep -E 'Signature|flags=|not signed' | tr '\n' ' ')"
    done
    say "- qt-no-rpath load commands: $(otool -l "$libs/qt-no-rpath.dylib" | grep -c LC_RPATH) LC_RPATH; QtCore framework: $(codesign -dvv "$qt_lib/QtCore.framework" 2>&1 | grep -E 'Signature|flags=|not signed' | tr '\n' ' ')"
    say ""

    say "| Host (signature) | Library | Outcome |"
    say "|---|---|---|"
    local variants="adhoc|-|runtime|--options runtime|runtime+dlv|--options runtime --entitlements $ent_dlv|runtime+dlv+jit|--options runtime --entitlements $ent_jit"
    local label rest
    rest=$variants
    while [ -n "$rest" ]; do
        label=${rest%%|*}
        rest=${rest#*|}
        flags=${rest%%|*}
        if [ "$rest" = "$flags" ]; then rest=; else rest=${rest#*|}; fi
        [ "$flags" = - ] && flags=
        host_dir=$out/hosts/$label
        mkdir -p "$host_dir"
        cp "$out/build/host" "$out/build/qthost" "$host_dir/"
        # shellcheck disable=SC2086  # the flags are words
        codesign --force --sign - $flags "$host_dir/host" "$host_dir/qthost" ||
            die "codesign of the hosts of $label failed"
        for sign_check in "$host_dir/host" "$host_dir/qthost"; do
            case $flags in
                *runtime*) codesign -dvv "$sign_check" 2>&1 | grep -q 'flags=.*runtime' ||
                    die "$sign_check: no runtime in the flags of the signature" ;;
                *) codesign -dvv "$sign_check" 2>&1 | grep -q 'flags=.*runtime' &&
                    die "$sign_check: runtime where none was asked for" ;;
            esac
        done
        say "<!-- $label: $(codesign -dvv "$host_dir/host" 2>&1 | grep 'flags=') -->"

        cell "$label" "ad hoc, linker-signed" "$label-plain-linker" "$host_dir/host" "$libs/plain-linker.dylib"
        cell "$label" "ad hoc, codesign -s -" "$label-plain-adhoc" "$host_dir/host" "$libs/plain-adhoc.dylib"
        if [ "${PROBE_RISKY:-0}" = 1 ]; then
            cell "$label" "no signature (codesign --remove-signature)" "$label-plain-unsigned" "$host_dir/host" "$libs/plain-unsigned.dylib"
            cell "$label" "ad hoc + com.apple.quarantine" "$label-plain-quarantine" "$host_dir/host" "$libs/plain-quarantine.dylib"
        else
            skipped "$label" "no signature (codesign --remove-signature)"
            skipped "$label" "ad hoc + com.apple.quarantine"
        fi
        cell "$label" "Qt lib, LC_RPATH to a second Qt (QLibrary, host has QtCore)" "$label-qt-rpath-qtB" "$host_dir/qthost" "$libs/qt-rpath-qtB.dylib"
        cell "$label" "Qt lib, LC_RPATH to the host's Qt (QLibrary)" "$label-qt-rpath-qtA" "$host_dir/qthost" "$libs/qt-rpath-qtA.dylib"
        cell "$label" "Qt lib, no LC_RPATH (QLibrary, host has QtCore)" "$label-qt-no-rpath" "$host_dir/qthost" "$libs/qt-no-rpath.dylib"
        cell "$label" "Qt lib linked to a Qt copy with an absolute install name (same version)" "$label-qt-other-name" "$host_dir/qthost" "$libs/qt-other-name.dylib"
        if [ -n "$alt_lib" ]; then
            cell "$label" "Qt lib linked to another Qt version, absolute install name" "$label-qt-other-version-other-name" "$host_dir/qthost" "$libs/qt-other-version-other-name.dylib"
            cell "$label" "Qt lib linked to another Qt version, install name of the installers, LC_RPATH to it" "$label-qt-other-version-same-name" "$host_dir/qthost" "$libs/qt-other-version-same-name.dylib"
        fi
    done
}

# ---------------------------------------------------------------------------
# Linux

# max_version <elf> <prefix>: the highest <prefix>_x.y.z the ELF needs (undefined
# symbols) or defines.
max_version() {
    objdump -T "$1" 2>/dev/null | grep -o "$2_[0-9][0-9.]*" | sort -Vu | tail -n 1
}

linux_probe() {
    local root=${APPIMAGE_ROOT:?APPIMAGE_ROOT: the unpacked AppImage (squashfs-root)}
    local cxx=${CXX:-}
    local app_qt app_lib_dir libstdcxx file max best best_file

    if [ -z "$cxx" ]; then
        if command -v clang++-20 >/dev/null; then cxx=clang++-20; else cxx=clang++; fi
    fi
    local cc=${cxx%++*}${cxx#*++}
    app_qt=$(find "$root/usr/lib" -name 'libQt6Core.so.6' | head -n 1)
    [ -n "$app_qt" ] || { echo "no libQt6Core.so.6 in $root/usr/lib" >&2; return 1; }
    app_lib_dir=$(dirname "$app_qt")

    # shellcheck disable=SC1091
    say "Machine: $(. /etc/os-release && echo "$PRETTY_NAME"), $(uname -m), glibc $(ldd --version | head -n 1 | grep -o '[0-9.]*$')"
    say "Compiler: $($cxx --version | head -n 1)"
    say "GCC installation chosen by it: $(echo | $cxx -x c++ -v -E - 2>&1 | grep 'Selected GCC' || echo '(none shown)')"
    say "Distro Qt: $(pkg-config --modversion Qt6Core) (qt6-base-dev); AppImage Qt: $app_qt"
    say ""

    mkdir -p "$out/build" "$out/ld"
    $cc -O0 -I "$here" "$here/host.c" -o "$out/build/host" -ldl || return 1
    $cc -O0 -I "$here" "$here/host.c" -o "$out/build/host-needed" -ldl \
        -Wl,--no-as-needed -L"$app_lib_dir" -Wl,-rpath-link,"$app_lib_dir" \
        -Wl,-rpath,"$app_lib_dir" -l:libQt6Core.so.6 || return 1
    $cc -shared -fPIC -O0 "$here/lib.c" -o "$out/build/libplain.so" || return 1
    # As the CI builds: clang, C++23, the Qt of the machine.
    # shellcheck disable=SC2046  # pkg-config prints words
    $cxx -std=c++23 -O2 -fPIC -shared "$here/qtlib.cc" -o "$out/build/libqt.so" \
        $(pkg-config --cflags Qt6Core) -lQt6Core || return 1

    say "| Host | Library | Outcome |"
    say "|---|---|---|"
    # The loader log of a cell: how many libQt6Core were initialised, from where.
    ld_cell() {
        local host=$1 lib=$2 name=$3 libs
        shift 3
        rm -f "$out/ld/$name".*
        LD_DEBUG=libs LD_DEBUG_OUTPUT="$out/ld/$name" run_cell "$out/cells/$name.txt" "$@"
        libs=$(cat "$out/ld/$name".* 2>/dev/null | sed -n 's/.*calling init: \(.*libQt6Core\.so\.6\)$/\1/p' | sort | uniq -c | tr '\n' ' ')
        say "| $host | $lib | $(outcome "$cell_rc" "$out/cells/$name.txt"); ld.so initialised: ${libs:-none} |"
    }
    ld_cell "plain" "no dependency" plain "$out/build/host" "$out/build/libplain.so"
    ld_cell "plain, no Qt loaded" "Qt lib of the distro Qt" qt-alone "$out/build/host" "$out/build/libqt.so"
    ld_cell "dlopen()s the AppImage's libQt6Core first" "Qt lib of the distro Qt" qt-preload \
        "$out/build/host" --preload "$app_qt" "$out/build/libqt.so"
    ld_cell "links the AppImage's libQt6Core (DT_NEEDED)" "Qt lib of the distro Qt" qt-needed \
        "$out/build/host-needed" "$out/build/libqt.so"
    say ""

    say "GLIBCXX_ (the highest version of the symbol versions):"
    say "- the Qt library built by $($cxx --version | head -n 1 | grep -o 'version [0-9.]*'): GLIBCXX $(max_version "$out/build/libqt.so" GLIBCXX), CXXABI $(max_version "$out/build/libqt.so" CXXABI), GLIBC $(max_version "$out/build/libqt.so" GLIBC)"
    libstdcxx=$($cxx -print-file-name=libstdc++.so.6)
    libstdcxx=$(realpath "$libstdcxx")
    say "- the stock libstdc++ of this image ($libstdcxx; $(dpkg-query -W -f='${Package} ${Version}' libstdc++6)): provides up to GLIBCXX $(max_version "$libstdcxx" GLIBCXX), CXXABI $(max_version "$libstdcxx" CXXABI)"
    say "- libstdc++ inside the AppImage: $(find "$root" -name 'libstdc++*' | head -n 3 | tr '\n' ' ')(none means the AppImage leaves it to the machine)"
    best=; best_file=
    while IFS= read -r file; do
        file -b "$file" | grep -q '^ELF' || continue
        max=$(max_version "$file" GLIBCXX)
        if [ -n "$max" ] && { [ -z "$best" ] || [ "$(printf '%s\n%s\n' "$best" "$max" | sort -V | tail -n 1)" != "$best" ]; }; then
            best=$max
            best_file=$file
        fi
    done < <(find "$root/usr" -type f \( -name 'roost*' -o -name 'claude-adapter' -o -name '*.so*' \))
    say "- the highest GLIBCXX the AppImage's own binaries and libraries need: ${best:-none} (${best_file#"$root"/})"
    say "- the highest GLIBCXX of the AppImage's libQt6Core: $(max_version "$app_qt" GLIBCXX), of the roost and roostd binaries: $(max_version "$root/usr/bin/roost" GLIBCXX), $(max_version "$root/usr/bin/roostd" GLIBCXX)"
}

case $(uname -s) in
    Darwin) mac_probe || { echo "the probe could not be built" >&2; exit 1; } ;;
    Linux) linux_probe || { echo "the probe could not be built" >&2; exit 1; } ;;
    *) echo "macOS or Linux" >&2; exit 2 ;;
esac
exit 0
