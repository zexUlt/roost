#!/usr/bin/env bash
# Holds tools/macos_signing.sh to a table: with and without the secrets,
# required or not, another key, a failed import. `security` is a fake first in
# PATH, so no keychain of the machine is touched; the .p12 is any text.
#
# Usage: tools/macos_signing_test.sh
set -uo pipefail

tool="$(cd "$(dirname "$0")" && pwd)/macos_signing.sh"
failures=0
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir "$work/bin"
cat >"$work/bin/security" <<'FAKE'
#!/usr/bin/env bash
echo "$*" >>"$FAKE_DIR/calls"
case $1 in
    create-keychain) touch "${!#}" ;;
    delete-keychain) rm "$2" ;;
    import) [ "${FAKE_IMPORT:-ok}" = ok ] ;;
    find-identity) echo "  1) $FAKE_IDENTITY \"roost code signing\"" ;;
    list-keychains) if [ $# -eq 3 ]; then echo '    "/home of/login.keychain-db"'; fi ;;
esac
FAKE
chmod +x "$work/bin/security"

ours=$(openssl x509 -in "$(dirname "$tool")/../packaging/macos/roost-signing.crt" -noout -fingerprint -sha1 |
    sed 's/^.*=//; s/://g')
text=$(printf 'not a real key' | base64)

# check <name> <want: exit code and stdout> <variables of the run...>
check() {
    local name=$1 want=$2 out code left
    shift 2
    rm -rf "$work/temp"
    mkdir "$work/temp"
    : >"$work/calls"
    out=$(env -u MACOS_SIGN_P12 -u MACOS_SIGN_PASSWORD -u ROOST_SIGN_REQUIRED \
        PATH="$work/bin:$PATH" FAKE_DIR="$work" FAKE_IDENTITY="$ours" \
        GITHUB_ACTIONS=true RUNNER_TEMP="$work/temp" "$@" "$tool" setup 2>"$work/err")
    code=$?
    if [ "$code $out" != "$want" ]; then
        printf 'FAIL %s\n  want: %s\n  got:  %s\n' "$name" "$want" "$code $out"
        failures=$((failures + 1))
    fi
    if grep -q -e "$text" -e 'not a real key' -e 'pass-word' "$work/err"; then
        printf 'FAIL %s: a secret is in the log\n' "$name"
        failures=$((failures + 1))
    fi
    # As after a killed setup, whose trap did not run.
    : >"$work/temp/roost-signing.p12"
    if ! env PATH="$work/bin:$PATH" FAKE_DIR="$work" GITHUB_ACTIONS=true RUNNER_TEMP="$work/temp" "$tool" cleanup; then
        printf 'FAIL %s: cleanup failed\n' "$name"
        failures=$((failures + 1))
    fi
    left=$(ls "$work/temp")
    if [ -n "$left" ]; then
        printf 'FAIL %s: cleanup left %s\n' "$name" "$left"
        failures=$((failures + 1))
    fi
}

secrets=(MACOS_SIGN_P12="$text" MACOS_SIGN_PASSWORD=pass-word)
check "the secrets" "0 $ours" "${secrets[@]}" ROOST_SIGN_REQUIRED=true
if ! grep -qxF 'list-keychains -d user -s /home of/login.keychain-db' "$work/calls"; then
    echo "FAIL cleanup: the search list is not put back"
    failures=$((failures + 1))
fi
check "no secrets, not required" "0 -"
check "no secrets, required" "1 " ROOST_SIGN_REQUIRED=true
check "only the password, required" "1 " MACOS_SIGN_PASSWORD=pass-word ROOST_SIGN_REQUIRED=true
check "another key" "1 " "${secrets[@]}" FAKE_IDENTITY=0000000000000000000000000000000000000000
check "a failed import" "1 " "${secrets[@]}" FAKE_IMPORT=no
check "outside CI" "1 " "${secrets[@]}" GITHUB_ACTIONS=

if [ "$failures" -ne 0 ]; then
    echo "$failures failed"
    exit 1
fi
echo "macos_signing.sh: ok"
