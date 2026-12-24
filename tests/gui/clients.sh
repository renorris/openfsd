#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The launcher's clients against the fake adapter (fake-adapter.sh), without
# a window, a client or a network: make clients-check.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
export OPENFSD_CLIENT_ADAPTERS=$t/adapters OPENFSD_CLIENT_FIND=$t/find OPENFSD_CLIENT_WINE=/bin/sh FAKE_DIR=$t/fake
mkdir -p "$t/fake"
link='openfsd://fly.example.net:6810#pwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc'
fails=0 checks=0
# adapter ID PROGRAM: installed, version 1.0.0, and the client is here
adapter() {
    mkdir -p "$t/adapters/$1/1.0.0"
    cp "$here/tests/gui/fake-adapter.sh" "$t/adapters/$1/1.0.0/$2"
    echo 1.0.0 >"$t/adapters/$1/current"
    echo "$1 C:\\Clients\\$1|2.0" >>"$t/find"
}
run() { echo "${3-secret word}" | "$here/build/clients-test" "$t/cfg" "$1" "$link" 1000003 "${2:-10}" >"$t/log" 2>&1 || true; }
has() { checks=$((checks + 1)); grep -qF -- "$2" "${3:-$t/log}" || { echo "FAIL $1: no \"$2\" in"; sed 's/^/    /' "${3:-$t/log}"; fails=$((fails + 1)); }; }
hasnt() { checks=$((checks + 1)); ! grep -qF -- "$2" "${3:-$t/log}" || { echo "FAIL $1: \"$2\" in"; sed 's/^/    /' "${3:-$t/log}"; fails=$((fails + 1)); }; }
adapter vrc openfsd-vrc.exe
adapter vpilot OpenfsdVpilot.exe

# An adapter that refuses at once writes its last status within milliseconds of
# its start, over whatever an earlier run left: its words must show, every time.
echo unsupported >"$t/fake/vrc"
for i in $(seq 1 25); do
    mkdir -p "$t/cfg/vrc"
    echo '{"stopped":true,"error":"Words of an earlier run."}' >"$t/cfg/vrc/status.json"
    run vrc
    has "refused at once ($i)" "unsupported: This version of vrc is not supported yet. The adapter works with vrc 1.0."
    hasnt "refused at once ($i)" "earlier run"
done

echo wrong >"$t/fake/vrc"
run vrc
has "a refused account" "failed: The server refused the account: wrong CID or password."
echo crash >"$t/fake/vrc"
run vrc
has "an adapter that fails without a word" "failed: VRC did not start (the adapter ended with code 4)"

echo run >"$t/fake/vpilot"
(sleep 4 && touch "$t/fake/vpilot.close") &
run vpilot 20
has "a flight" "starting: Starting vPilot"
has "a flight" "running: vPilot is open: press Connect there"
has "a flight" "online: Online as TST1000003"
has "a flight" "(online with this account)"
has "a flight" "ready: vPilot closed"
has "the password" password "$t/fake/vpilot.pw"
hasnt "the password is not an argument" "secret word" "$t/fake/vpilot.args"
for a in --headless --no-dialogs --join "$link" --state --cid 1000003 --network fly.example.net --client 'C:\Clients\vpilot' --password-stdin; do
    has "the contract's arguments" "$a" "$t/fake/vpilot.args"
done
wait
echo wrong >"$t/fake/vpilot"
run vpilot 10 ""
has "no password" none "$t/fake/vpilot.pw"
rm -r "$t/adapters/vpilot"
run vpilot
has "no adapter" "not started: "

echo "clients: $checks checks, $fails failures"
[ "$fails" = 0 ]
