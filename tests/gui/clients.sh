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
run() { echo "${3-secret word}" | "$here/build/clients-test" "$t/cfg" "$1" "$link" 1000003 "${2:-10}" "${4:-1}" >"$t/log" 2>&1 || true; }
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

# A program of the client's own is open first, for a minute of the launcher's clock: its words show,
# no time limit counts, nothing is started twice, and the client's own start is timed from its end.
echo prepare >"$t/fake/vrc"
: >"$t/fake/starts"
(sleep 6 && touch "$t/fake/vrc.close") &
run vrc 20 "secret word" 20
wait
has "a set-up first" "preparing: Finish the set-up of vrc that is open."
has "a set-up first: not twice" "again while preparing: VRC is open already."
has "a set-up first: then the client" "online: Online as TST1000003"
hasnt "a set-up has no time limit" "failed:"
hasnt "a set-up has no time limit" "does not answer"
checks=$((checks + 1))
[ "$(wc -l <"$t/fake/starts")" -eq 1 ] || { echo "FAIL started $(wc -l <"$t/fake/starts") times"; fails=$((fails + 1)); }
echo prepare-no >"$t/fake/vrc"
run vrc 20
has "a set-up, then an unknown version" "unsupported: This version of vrc is not supported yet."

echo run >"$t/fake/vpilot"
(sleep 4 && touch "$t/fake/vpilot.close") &
run vpilot 20
has "a flight" "starting: Starting vPilot"
has "a flight" "running: vPilot is open: press Connect there"
has "a flight" "online: Online as TST1000003"
has "a flight: not twice" "again while online: vPilot is open already."
has "a flight: not twice" "again while starting: vPilot is open already."
has "a flight" "(online with this account)"
has "a flight" "ready: vPilot closed"
has "the password" password "$t/fake/vpilot.pw"
hasnt "the password is not an argument" "secret word" "$t/fake/vpilot.args"
for a in --headless --no-dialogs --join "$link" --state --cid 1000003 --network fly.example.net --client 'C:\Clients\vpilot' --password-stdin; do
    has "the contract's arguments" "$a" "$t/fake/vpilot.args"
done
wait
echo wrong >"$t/fake/vpilot"
CLIENTS_NETWORK='The "Náš"  net \ $HOME ✈' run vpilot 10 ""
has "what the server calls itself" 'The "Náš" net \ $HOME ✈' "$t/fake/vpilot.args"
has "no password" none "$t/fake/vpilot.pw"
# a release server without its key is refused; the clients whose adapters are here still start
echo run >"$t/fake/vpilot"
(sleep 2 && touch "$t/fake/vpilot.close") &
OPENFSD_CLIENT_UPDATE_URL=http://127.0.0.1:1 run vpilot
has "a release server without a key" "no updates: OPENFSD_CLIENT_UPDATE_URL needs"
has "a release server without a key" "online: Online as TST1000003"
wait
rm -r "$t/adapters/vpilot"
run vpilot
has "no adapter" "not started: "

echo "clients: $checks checks, $fails failures"
[ "$fails" = 0 ]
