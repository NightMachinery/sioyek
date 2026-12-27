#!/usr/bin/env bash
# Exercise real Darwin swaps on disposable directories, without touching the app.
set -eu
source "$(dirname "$0")/install_mac.sh"
root=$(mktemp -d /private/tmp/test-install.XXXXXXXX)
trap 'rm -rf -- "$root"' EXIT
BUILD_APP="$root/src"
INSTALL_APP="$root/sioyek.app"
mkdir "$BUILD_APP"
touch "$BUILD_APP/new"
macos-local-signing() { return 1; }
codesign() { [[ "$mode" != sign ]]; }
trash() { [[ "$mode" != trash ]] || return 1; mv "$1" "$root/old"; }
cp() { echo "$3" > "$root/path"; command cp "$@"; [[ "$mode" != copy ]]; }
python3() { [[ "$mode" != swap ]] || return 1; command python3 "$@"; }
for mode in fresh copy sign swap trash success; do
    set +e
    ( set -e; publish_bundle )
    result=$?
    set -e
    echo "$mode $result"
    test ! -e "$(dirname "$(cat "$root/path")")"
    case "$mode" in
      fresh) test "$result" = 0; touch "$INSTALL_APP/previous";;
      success) test "$result" = 0; test -f "$root/old/previous"; test ! -e "$INSTALL_APP/previous";;
      *) test "$result" != 0; test -f "$INSTALL_APP/previous";;
    esac
done
