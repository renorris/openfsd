#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# A client adapter that only follows the launch contract (docs/adapters.md),
# for tests of the launcher (tests/gui/launcher.sh): it takes the contract's
# command line, reads the password, and plays a client that is opened,
# connects and is closed, through its status file. No client, no network.
#
# What it does is in FAKE_DIR/<id> (or FAKE_DIR/all), one word:
#   run          open, then online after a second, until FAKE_DIR/<id>.close is there (the default)
#   open         open, never online
#   unsupported  exit code 3 at once, as for a build of the client it does not know
#   crash        exit code 4 without a word
#   silent       runs for 25 seconds without a word
#   wrong        the server refuses the account
#   prepare      a program of the client's own is open for three seconds first, then as run
#   prepare-no   the same, but then exit code 3
# FAKE_DIR/<id>.voice: what it says about voice while online, the word and,
# after a space, what is wrong. Version 1 is from before voice: it refuses
# --voice, as every adapter does with an option it does not know.
# It writes its command line to FAKE_DIR/<id>.args and "password" or "none"
# to FAKE_DIR/<id>.pw: whether it was given one, never the password.
set -u
id=$(basename "$0" .exe)
id=${id#openfsd-}
[ "$id" = OpenfsdVpilot ] && id=vpilot
dir=${FAKE_DIR:?} state='' cid=''
version=$(basename "$(dirname "$0")")
: >"$dir/$id.args"
for a in "$@"; do printf '%s\n' "$a" >>"$dir/$id.args"; done
while [ $# -gt 0 ]; do
    case $1 in
    --state) state=$2; shift ;;
    --cid) cid=$2; shift ;;
    --join | --name | --network | --p2p | --p2p-group | --client | --hold) shift ;;
    --voice)
        case $version in 1.*) echo "fake adapter: unknown option $1" >&2; exit 2 ;; esac
        shift ;;
    --password-stdin | --headless | --no-dialogs) ;;
    --) break ;;
    *) echo "fake adapter: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done
IFS= read -r pw || pw=
if [ -n "$pw" ]; then echo password; else echo none; fi >"$dir/$id.pw"
pw=
voice=off voice_error=
say() {
    printf '{"client_connected":%s,"online":%s,"reconnecting":false,"callsign":"%s","stopped":%s,"error":"%s","updates_told":false,"voice":"%s","voice_error":"%s"}' \
        "$@" "$voice" "$voice_error" \
        >"$state/status.json.new" && mv -f "$state/status.json.new" "$state/status.json"
}
mode=run
for f in "$dir/$id.$version" "$dir/$id" "$dir/all"; do
    if [ -f "$f" ]; then mode=$(cat "$f"); break; fi
done
echo "$id $version $mode" >>"$dir/starts"
case $mode in
unsupported)
    say false false "" true "This version of $id is not supported yet. The adapter works with $id 1.0."
    exit 3
    ;;
crash) exit 4 ;;
silent) sleep 25; exit 0 ;;
wrong)
    say false false "" false ""
    sleep 1
    say false false "" true "The server refused the account: wrong CID or password."
    exit 0
    ;;
esac
case $mode in
prepare*)
    for i in 1 2 3; do
        printf '{"client_connected":false,"online":false,"stopped":false,"preparing":true,"message":"%s","error":""}' \
            "Finish the set-up of $id\u0007\n that is open." >"$state/status.json.new" &&
            mv -f "$state/status.json.new" "$state/status.json"
        sleep 1
    done
    if [ "$mode" = prepare-no ]; then
        say false false "" true "This version of $id is not supported yet. The adapter works with $id 1.0."
        exit 3
    fi
    ;;
esac
say false false "" false ""
sleep 1
if [ -f "$dir/$id.voice" ]; then
    read -r voice voice_error <"$dir/$id.voice" || true
fi
i=0
while [ ! -f "$dir/$id.close" ] && [ $i -lt 120 ]; do
    if [ "$mode" = open ]; then say false false "" false ""; else say true true "TST$cid" false ""; fi
    sleep 1
    i=$((i + 1))
done
rm -f "$dir/$id.close"
say false false "" true ""
