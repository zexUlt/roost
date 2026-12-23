#!/usr/bin/env bash
# The signing keychain of a CI runner for tools/package_macos.sh (11-build.md).
#
#   setup    a temporary keychain with the certificate and the key from the
#            environment: MACOS_SIGN_P12 (base64 of a .p12) and
#            MACOS_SIGN_PASSWORD. Prints the identity for ROOST_SIGN_IDENTITY
#            on stdout: the SHA-1 of packaging/macos/roost-signing.crt, or `-`
#            (ad hoc) without the secrets (a run of a fork). With
#            ROOST_SIGN_REQUIRED=true (a release, the beta) no secrets is an
#            error.
#   cleanup  removes the keychain; safe to run when setup did nothing.
#
# It changes the keychain search list of the user, so it runs on a CI runner
# only. Nothing of the secrets is printed.
set -euo pipefail

usage="usage: tools/macos_signing.sh setup|cleanup"
command=${1:?$usage}
root=$(cd "$(dirname "$0")/.." && pwd -P)

if [ "${GITHUB_ACTIONS:-}" != true ]; then
    echo "macos_signing.sh changes the keychains of the machine: CI only" >&2
    exit 1
fi
keychain=${RUNNER_TEMP:?}/roost-signing.keychain-db
searched=$RUNNER_TEMP/roost-signing.search-list
p12=$RUNNER_TEMP/roost-signing.p12

case $command in
    setup)
        if [ -z "${MACOS_SIGN_P12:-}" ] || [ -z "${MACOS_SIGN_PASSWORD:-}" ]; then
            if [ "${ROOST_SIGN_REQUIRED:-}" = true ]; then
                echo "::error::the secret MACOS_SIGN_P12 or MACOS_SIGN_PASSWORD is empty" >&2
                exit 1
            fi
            echo "no signing secrets: the package is signed ad hoc" >&2
            echo -
            exit 0
        fi
        identity=$(openssl x509 -in "$root/packaging/macos/roost-signing.crt" -noout -fingerprint -sha1 |
            sed 's/^.*=//; s/://g')
        umask 077
        trap 'rm -f "$p12"' EXIT
        printf '%s' "$MACOS_SIGN_P12" | base64 --decode >"$p12"
        # Of the keychain made here: nobody else needs it.
        password=$(openssl rand -hex 24)
        security create-keychain -p "$password" "$keychain"
        # No auto-lock while the package is being built.
        security set-keychain-settings "$keychain"
        security unlock-keychain -p "$password" "$keychain"
        security import "$p12" -f pkcs12 -k "$keychain" -P "$MACOS_SIGN_PASSWORD" -T /usr/bin/codesign >&2
        # Without it codesign waits for a click in a window.
        security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$password" "$keychain" >/dev/null
        # codesign finds an identity in the keychains of the search list only.
        security list-keychains -d user | sed 's/^ *"//; s/"$//' >"$searched"
        list=("$keychain")
        while IFS= read -r line; do
            list+=("$line")
        done <"$searched"
        security list-keychains -d user -s "${list[@]}"
        found=$(security find-identity "$keychain")
        if ! grep -q "$identity" <<<"$found"; then
            printf '%s\n' "$found" >&2
            echo "::error::MACOS_SIGN_P12 is not the key of packaging/macos/roost-signing.crt ($identity)" >&2
            exit 1
        fi
        echo "$identity"
        ;;
    cleanup)
        # Left only by a setup that was killed.
        rm -f "$p12"
        if [ -s "$searched" ]; then
            list=()
            while IFS= read -r line; do
                list+=("$line")
            done <"$searched"
            security list-keychains -d user -s "${list[@]}"
            rm -f "$searched"
        fi
        if [ -f "$keychain" ]; then
            security delete-keychain "$keychain"
        fi
        ;;
    *)
        echo "$usage" >&2
        exit 2
        ;;
esac
