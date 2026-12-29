#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The launcher's clients against the fake adapter (fake-adapter.sh), without
# a window, a client or a network: make clients-check. CLIENTS_TEST: another
# build of clients-test.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
export OPENFSD_CLIENT_ADAPTERS=$t/adapters OPENFSD_CLIENT_FIND=$t/find OPENFSD_CLIENT_WINE=/bin/sh FAKE_DIR=$t/fake
mkdir -p "$t/fake"
clients_test=${CLIENTS_TEST:-$here/build/clients-test}
link='openfsd://fly.example.net:6810#pwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc'
fails=0 checks=0
# installed ID PROGRAM VERSION; the client under test is v2.0.0 (clients.c)
installed() {
    mkdir -p "$t/adapters/$1/$3"
    cp "$here/tests/gui/fake-adapter.sh" "$t/adapters/$1/$3/$2"
    echo "$3" >"$t/adapters/$1/current"
}
# adapter ID PROGRAM: installed, version 1.0.0, and the client is here
adapter() {
    installed "$1" "$2" 1.0.0
    echo "$1 C:\\Clients\\$1|2.0" >>"$t/find"
}
run() { echo "${3-secret word}" | "$clients_test" "$t/cfg" "$1" "$link" 1000003 "${2:-10}" "${4:-1}" >"$t/log" 2>&1 || true; }
has() { checks=$((checks + 1)); grep -qF -- "$2" "${3:-$t/log}" || { echo "FAIL $1: no \"$2\" in"; sed 's/^/    /' "${3:-$t/log}"; fails=$((fails + 1)); }; }
# ours KEY [NAME=VALUE...]: a text of the program's own (locale/en.toml)
ours() { python3 "$here/tests/locale/texts.py" "$@" || echo "no text $1"; }
hasnt() { checks=$((checks + 1)); ! grep -qF -- "$2" "${3:-$t/log}" || { echo "FAIL $1: \"$2\" in"; sed 's/^/    /' "${3:-$t/log}"; fails=$((fails + 1)); }; }
adapter vrc openfsd-vrc.exe
adapter vpilot OpenfsdVpilot.exe

# An adapter that refuses at once writes its last status within milliseconds of
# its start, over whatever an earlier run left: its words must show, every time.
echo unsupported >"$t/fake/vrc"
looking=$(ours gui.clients.looking)
for i in $(seq 1 25); do
    mkdir -p "$t/cfg/vrc"
    echo '{"stopped":true,"error":"Words of an earlier run."}' >"$t/cfg/vrc/status.json"
    run vrc
    has "refused at once ($i)" "unsupported: This version of vrc is not supported yet. The adapter works with vrc 1.0. $looking"
    hasnt "refused at once ($i)" "earlier run"
done

echo wrong >"$t/fake/vrc"
run vrc
has "a refused account" "failed: The server refused the account: wrong CID or password."
echo crash >"$t/fake/vrc"
run vrc
has "an adapter that fails without a word" "failed: $(ours gui.clients.start_failed client=VRC code=4)"

# A program of the client's own is open first, for a minute of the launcher's clock: its words show,
# no time limit counts, nothing is started twice, and the client's own start is timed from its end.
echo prepare >"$t/fake/vrc"
: >"$t/fake/starts"
(sleep 6 && touch "$t/fake/vrc.close") &
run vrc 20 "secret word" 20
wait
has "a set-up first" "preparing: Finish the set-up of vrc that is open."
has "a set-up first: not twice" "again while preparing: $(ours gui.clients.is_open client=VRC)"
has "a set-up first: then the client" "online: $(ours gui.clients.online_as callsign=TST1000003)"
hasnt "a set-up has no time limit" "failed:"
hasnt "a set-up has no time limit" "$(ours gui.clients.no_answer client=VRC)"
checks=$((checks + 1))
[ "$(wc -l <"$t/fake/starts")" -eq 1 ] || { echo "FAIL started $(wc -l <"$t/fake/starts") times"; fails=$((fails + 1)); }
echo prepare-no >"$t/fake/vrc"
run vrc 20
has "a set-up, then an unknown version" "unsupported: This version of vrc is not supported yet."

echo run >"$t/fake/vpilot"
(sleep 4 && touch "$t/fake/vpilot.close") &
run vpilot 20
has "a flight" "starting: $(ours gui.clients.starting client=vPilot)"
has "a flight" "running: $(ours gui.clients.open_pilot client=vPilot)"
has "a flight" "online: $(ours gui.clients.online_as callsign=TST1000003)"
has "a flight: not twice" "again while online: $(ours gui.clients.is_open client=vPilot)"
has "a flight: not twice" "again while starting: $(ours gui.clients.is_open client=vPilot)"
has "a flight" "(online with this account)"
has "a flight" "ready: $(ours gui.clients.closed client=vPilot)"
has "the password" password "$t/fake/vpilot.pw"
hasnt "the password is not an argument" "secret word" "$t/fake/vpilot.args"
for a in --headless --no-dialogs --join "$link" --state --cid 1000003 --network fly.example.net --client 'C:\Clients\vpilot' --password-stdin; do
    has "the contract's arguments" "$a" "$t/fake/vpilot.args"
done
wait
hasnt "an older adapter gets no settings for voice" --voice "$t/fake/vpilot.args"

# Adapters of this client's release get the settings for voice, whether they are there yet or not: one of
# the native framework and one of the managed. A newer adapter is not of this release either.
up=$(ours gui.clients.online_as callsign=TST1000003)
voice() { # ID PROGRAM WHAT-IT-SAYS
    installed "$1" "$2" 2.0.0
    echo run >"$t/fake/$1"
    echo "$3" >"$t/fake/$1.voice"
    (sleep 3 && touch "$t/fake/$1.close") &
    run "$1"
    wait
    rm "$t/fake/$1.voice"
    checks=$((checks + 1))
    [ "$(grep -A1 -xF -- --voice "$t/fake/$1.args" | tail -1)" = "$t/cfg/voice.conf" ] ||
        { echo "FAIL $1: --voice $t/cfg/voice.conf is not in"; sed 's/^/    /' "$t/fake/$1.args"; fails=$((fails + 1)); }
}
rm -f "$t/cfg/voice.conf"
voice vrc openfsd-vrc.exe ready
has "voice: native" "online: $(ours gui.clients.voice_ready "online=$up")"
voice vpilot OpenfsdVpilot.exe none
has "voice: managed" "online: $(ours gui.clients.voice_none "online=$up")"
echo "headset-volume 80" >"$t/cfg/voice.conf"
voice vrc openfsd-vrc.exe "ready The microphone is not connected."
has "voice: no microphone" "online: $(ours gui.clients.voice_error "online=$(ours gui.clients.voice_ready "online=$up")" "error=The microphone is not connected.")"
voice vpilot OpenfsdVpilot.exe muted
has "voice: muted" "online: $(ours gui.clients.voice_muted "online=$up")"
voice vrc openfsd-vrc.exe "of-a-later-release Something."
has "voice: a word from later" "online: $up"
hasnt "voice: a word from later" "Something."
for v in 2.0.1 2.0.0-rc.1; do
    installed vrc openfsd-vrc.exe $v
    echo wrong >"$t/fake/vrc"
    run vrc
    hasnt "voice: adapter $v" --voice "$t/fake/vrc.args"
done
installed vrc openfsd-vrc.exe 1.0.0
installed vpilot OpenfsdVpilot.exe 1.0.0

echo wrong >"$t/fake/vpilot"
CLIENTS_NETWORK='The "Náš"  net \ $HOME ✈' run vpilot 10 ""
has "what the server calls itself" 'The "Náš" net \ $HOME ✈' "$t/fake/vpilot.args"
has "no password" none "$t/fake/vpilot.pw"
# a release server without its key is refused; the clients whose adapters are here still start
echo run >"$t/fake/vpilot"
(sleep 2 && touch "$t/fake/vpilot.close") &
OPENFSD_CLIENT_UPDATE_URL=http://127.0.0.1:1 run vpilot
has "a release server without a key" "$(ours gui.log.no_updates_key)"
has "a release server without a key" "online: $(ours gui.clients.online_as callsign=TST1000003)"
wait
rm -r "$t/adapters/vpilot"
run vpilot
has "no adapter" "not started: $(ours gui.clients.not_installed client=vPilot)"

if [ "$(uname -s)" = Darwin ]; then # an application says its version itself
    app=$t/With\ space/xPilot.app
    mkdir -p "$app/Contents"
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' '<plist version="1.0"><dict><key>CFBundleShortVersionString</key>' \
        '<string>4.0.0-beta.9</string></dict></plist>' >"$app/Contents/Info.plist"
    (cd "$t" && unset OPENFSD_CLIENT_FIND && "$clients_test" --look xpilot "$app" >"$t/log")
    has "an application's version" "$app|4.0.0-beta.9"
    rm "$app/Contents/Info.plist"
    (cd "$t" && unset OPENFSD_CLIENT_FIND && "$clients_test" --look xpilot "$app" >"$t/log")
    has "an application without one" "$app|#"
fi

echo "clients: $checks checks, $fails failures"
[ "$fails" = 0 ]
