#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The launcher from a join link to an open client, on this desktop: a real
# openfsd server, a release server on loopback with an adapter list signed by
# a test key, and the fake adapter (fake-adapter.sh) in place of clients.
# Every step leaves a screenshot in DIR/shots to look at.
#
#   make VERSION=v2.0.0-test.1 client && make openfsd build/release-sign && tests/gui/launcher.sh DIR
#
# macOS and Linux with a display. It has settings of its own (DIR/cfg) and
# leaves the user's key store and sound devices alone: the voice page gets a
# file for a microphone and silence for a headset. CLIENT, SERVER and SIGN name
# builds in other places.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
dir=${1:?usage: tests/gui/launcher.sh DIR}
client=${CLIENT:-$here/openfsd-client} server=${SERVER:-$here/openfsd} sign=${SIGN:-$here/build/release-sign}
mkdir -p "$dir"
dir=$(cd "$dir" && pwd)
rm -rf "$dir/cfg" "$dir/cfg2" "$dir/cfg3" "$dir/client.log" "$dir/shots" "$dir/www" "$dir/fake" "$dir/srv" "$dir/adapters" "$dir/pk"
v=$("$client" --version | grep -oE ' v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$' | tr -d ' ') ||
    { echo "launcher.sh: the client needs a release's version to have adapters: make VERSION=v2.0.0-test.1 client" >&2; exit 2; }
www=$dir/www/download/$v
mkdir -p "$dir/shots" "$www" "$dir/fake" "$dir/srv" "$dir/pk"
http=${LAUNCHER_TEST_PORT:-8951}
pids=()
trap 'for p in "${pids[@]}" $(pgrep -f -- "--quiet --config $dir/cfg --link"); do kill "$p" 2>/dev/null || true; done' EXIT
fails=0 checks=0
ours() { python3 "$here/tests/locale/texts.py" "$@" || echo "no text $1"; } # a text of the client's own (locale/en.toml)
is() { checks=$((checks + 1)); if "${@:2}" >/dev/null 2>&1; then :; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
until_ok() { for _ in $(seq 1 60); do "$@" >/dev/null 2>&1 && return 0; sleep 0.1; done; return 1; }

# ---- the network
"$server" --db "$dir/srv/openfsd.db" --http "127.0.0.1:$http" --v2-listen "127.0.0.1:$((http - 2000))" \
    --v2-public-host 127.0.0.1 --fsd-legacy off --demo-pilots 6 --sweatbox on >"$dir/srv/log" 2>&1 &
pids+=($!)
until_ok grep -q 'v2 join link' "$dir/srv/log" || { tail "$dir/srv/log"; exit 1; }
link=$(sed -n 's/.*v2 join link: //p' "$dir/srv/log" | head -1)
PW=$(sed -n 's/.*created administrator: CID 1, password \([^ ]*\).*/\1/p' "$dir/srv/log")
export PW

# ---- the releases: no newer client, and this one's adapters
eval "$("$sign" keygen | awk '$1 == "secret" { print "sec=" $2 } $1 == "public" { print "pub=" $2 }')"
echo '[]' >"$dir/www/releases"
: >"$dir/pk/lines"
# adapter ID PROGRAM VERSION SUPPORTS [BUILDS]: on the list, in place of an earlier one
adapter() {
    rm -rf "$dir/pk/files" && mkdir "$dir/pk/files"
    cp "$here/tests/gui/fake-adapter.sh" "$dir/pk/files/$2"
    z=openfsd-adapter-$1-windows-x86_64.zip
    sed -i.bak "/^[a-z]* $1 /d" "$dir/pk/lines"
    python3 -I "$here/tools/adapter-check.py" pack "$dir/pk/files" "$www/$z"
    echo "adapter $1 windows-x86_64 $3 $z $(python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$www/$z")" >>"$dir/pk/lines"
    echo "supports $1 windows-x86_64 $4" >>"$dir/pk/lines"
    [ -z "${5:-}" ] || echo "builds $1 windows-x86_64 $5" >>"$dir/pk/lines"
}
publish() {
    l=$www/openfsd-adapters.manifest
    "$sign" adapters "$v" "$dir/pk/lines" >"$l"
    OPENFSD_RELEASE_SIGNING_KEY=$sec "$sign" sign "$l" >"$l.sig"
}
adapter vpilot OpenfsdVpilot.exe 1.0.0 "3.12.0 3.12.1"
adapter euroscope openfsd-euroscope.exe 1.0.0 "3.2.14"
adapter vrc openfsd-vrc.exe 1.0.0 "1.3.0" "1.3.0=#4096"
adapter swift openfsd-swift.exe 1.0.0 "0.15.170" "0.15.170=#8192"
adapter vatsys openfsd-vatsys.exe 1.0.0 "1.4.20" "1.4.20=0.9.77.3"
publish
python3 -m http.server --bind 127.0.0.1 --directory "$dir/www" $((http + 1)) >"$dir/www.log" 2>&1 &
pids+=($!)
until_ok curl -fsS "http://127.0.0.1:$((http + 1))/releases"
export OPENFSD_CLIENT_UPDATE_URL=http://127.0.0.1:$((http + 1)) OPENFSD_CLIENT_UPDATE_KEY=$pub OPENFSD_CLIENT_KEYSTORE=off
export OPENFSD_CLIENT_AUDIO=test
export OPENFSD_CLIENT_WINE=/bin/sh OPENFSD_CLIENT_FIND=$dir/find OPENFSD_CLIENT_ADAPTERS=$dir/adapters FAKE_DIR=$dir/fake

# rename NAME: the network, in the server's settings
rename() {
    api=http://127.0.0.1:$http/api/v1
    token=$(python3 -I -c 'import json,os;print(json.dumps({"cid":1,"password":os.environ["PW"]}))' |
        curl -fsS -H 'Content-Type: application/json' -d @- "$api/auth/login" |
        python3 -I -c 'import json,sys;print(json.load(sys.stdin)["data"]["access_token"])')
    python3 -I -c 'import json,sys;print(json.dumps({"key_value_pairs":[{"key":"FSD_SERVER_IDENT","value":sys.argv[1]}]}))' "$1" |
        curl -fsS -H "Authorization: Bearer $token" -H 'Content-Type: application/json' -d @- "$api/config/update" >/dev/null
}

# ---- the launcher
# go SECONDS SHOT ARGS...: run it for so long, then take its picture
go() { "$client" --config "$dir/cfg" --exit-after "$1" --screenshot "$dir/shots/$2.png" "${@:3}" >>"$dir/client.log" 2>&1; }
found() { printf '%s\n' "$@" >"$dir/find"; }
account=(--link "$link" --cid 1 --name "Jane Doe" --password-env PW)

found
go 1 01-first-start
go 1 02-join-link --url "$link"
is "a link alone saves nothing" bash -c "! grep -q '^net 1 link' '$dir/cfg/client.conf'"
go 1 03-bad-link --url "openfsd://not-a-link"
go 4 04-no-clients "${account[@]}"
is "before a sign-in the network has its address for a name" grep -qx 'net 1 title 127.0.0.1' "$dir/cfg/client.conf"
found 'vpilot C:\Clients\vPilot|3.12.1'
go 9 05-one-client-online "${account[@]}" --launch vpilot
is "the account was checked first" grep -q 'S1 logged in' "$dir/srv/log"
is "the adapter was installed" test -f "$dir/adapters/vpilot/1.0.0/OpenfsdVpilot.exe"
is "and started once" test "$(wc -l <"$dir/fake/starts")" -eq 1
is "with the password" grep -qx password "$dir/fake/vpilot.pw"
is "not on its command line" bash -c "! grep -qF -- '$PW' '$dir/fake/vpilot.args'"
is "nor in the settings or the log" bash -c "! grep -rqF -- '$PW' '$dir/cfg' '$dir/client.log'"
is "with the client's directory" grep -qxF 'C:\Clients\vPilot' "$dir/fake/vpilot.args"
is "with the name the network has in its settings" grep -A1 -x -- --network "$dir/fake/vpilot.args"
is "with the name the network has in its settings" grep -qx OPENFSD "$dir/fake/vpilot.args"
is "which is what the launcher calls it now" grep -qx 'net 1 title OPENFSD' "$dir/cfg/client.conf"
is "the account is known to work" grep -qx 'net 1 signed on' "$dir/cfg/client.conf"
touch "$dir/fake/vpilot.close"; sleep 2

rename 'Dublin "Náš"  Virtual'
go 9 16-renamed --launch vpilot
is "the next start needs no password and no check" grep -qx none "$dir/fake/vpilot.pw"
is "and the new name of a renamed network came all the same" grep -qx 'net 1 title Dublin "Náš" Virtual' "$dir/cfg/client.conf"
touch "$dir/fake/vpilot.close"; sleep 2
go 4 17-its-name-in-the-window --launch vpilot
is "the next window has it, whole" grep -qx 'Dublin "Náš" Virtual' "$dir/fake/vpilot.args"
touch "$dir/fake/vpilot.close"; sleep 2

found 'vpilot C:\Clients\vPilot|3.12.1' 'euroscope C:\Clients\EuroScope|3.2.14' 'vrc C:\Clients\VRC|#4096' \
    'swift C:\Clients\swift|#8192' 'vatsys C:\Clients\vatSys|0.9.77.3'
go 4 06-several-clients
go 4 07-all-clients --all-clients
echo wrong >"$dir/fake/euroscope"
go 8 08-refused-account "${account[@]}" --launch euroscope
echo silent >"$dir/fake/euroscope"
go 24 18-slow-start "${account[@]}" --launch euroscope
found 'vpilot C:\Clients\vPilot|3.12.1' 'vrc C:\Clients\VRC|1.3.1' 'vatsys C:\Clients\vatSys|0.9.78.1'
echo unsupported >"$dir/fake/vrc"
go 9 09-unsupported-version "${account[@]}" --launch vrc
adapter vrc openfsd-vrc.exe 1.0.1 "1.3.0 1.3.1"
publish
echo run >"$dir/fake/vrc.1.0.1"
go 12 10-newer-adapter-helps "${account[@]}" --launch vrc
is "the newer adapter was installed and started by itself" grep -q '^vrc 1.0.1 run' "$dir/fake/starts"
touch "$dir/fake/vrc.close"; sleep 2
found 'vpilot C:\Clients\vPilot|3.12.1'
echo unsupported >"$dir/fake/vpilot"
go 9 11-changed-client "${account[@]}" --launch vpilot
PW=nonsense go 6 12-wrong-password --link "$link" --cid 1 --name "Jane Doe" --password-env PW --launch vpilot
is "a wrong password starts nothing more" test "$(grep -c '^vpilot' "$dir/fake/starts")" -le 5
go 2 13-updates --programs
is "whether the network offers peer to peer is known" grep -qx 'net 1 p2p-offered off' "$dir/cfg/client.conf"
go 2 14-no-peer-to-peer --link "$link" --cid 1 --p2p nearby
"$client" --map --config "$dir/cfg3" --link "$link" --cid 1 --label OBS2 --password-env PW --p2p nearby \
    --exit-after 5 --screenshot "$dir/shots/15-map-no-peer-to-peer.png" >>"$dir/client.log" 2>&1

# ---- voice
is "nothing was said about voice so far, so there is no file" test ! -f "$dir/cfg/voice.conf"
is "adapters of another release are not told of it" bash -c "! grep -qxF -- --voice '$dir/fake/vpilot.args'"
tall=(--voice --size 920x1240)
go 2 19-voice "${tall[@]}"
OPENFSD_CLIENT_AUDIO=test:key go 2 20-voice-press-a-key "${tall[@]}"
OPENFSD_CLIENT_AUDIO=test:mic go 18 21-voice-silent-microphone "${tall[@]}"
# half a second of a hum that swells, half a second of nothing: about what speech does to the meter
mic=$(python3 -I -c 'import math, struct, sys, urllib.parse, wave
w = wave.open(sys.argv[1], "wb")
w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
tone = lambda i: sum(math.sin(i * math.tau * f / 48000) / k for k, f in enumerate((140, 280, 560, 1120), 1))
w.writeframes(b"".join(struct.pack("<h", int(5000 * tone(i) * math.sin(math.pi * i / 24000) if i < 24000 else 0) + i % 3) for i in range(48000)))
print(urllib.parse.quote(sys.argv[1]))' "$dir/mic.wav")
printf '%s\n' "input file:$mic Desk microphone" "speaker usb-1234 USB speaker" "headset-volume 80" \
    "push-to-talk tx key LeftCtrl; radio2 joy 044f:b10a 5 T.16000M" >"$dir/cfg/voice.conf"
chmod 600 "$dir/cfg/voice.conf" # as the launcher writes it: it reads no other
cp "$dir/cfg/voice.conf" "$dir/voice.was"
OPENFSD_CLIENT_AUDIO=test:mic go 2.3 22-voice-recording "${tall[@]}"
OPENFSD_CLIENT_AUDIO=test:mic go 7 23-voice-playing "${tall[@]}"
go 2 24-voice-first-screen --voice
is "looking changes nothing" cmp "$dir/voice.was" "$dir/cfg/voice.conf"
# an adapter of this release has voice, and says how it stands
adapter vpilot OpenfsdVpilot.exe "${v#v}" "3.12.0 3.12.1"
adapter vrc openfsd-vrc.exe "${v#v}" "1.3.0 1.3.1"
publish
echo run >"$dir/fake/vpilot"
echo run >"$dir/fake/vrc"
echo ready >"$dir/fake/vpilot.voice"
echo "ready The microphone is not connected." >"$dir/fake/vrc.voice"
found 'vpilot C:\Clients\vPilot|3.12.1' 'vrc C:\Clients\VRC|1.3.1'
rm -rf "${dir:?}/adapters"
go 3 13-updates --programs # the new list
go 9 25-online-with-voice "${account[@]}" --launch vpilot
is "an adapter of this release gets the settings for voice" grep -qxF "$dir/cfg/voice.conf" "$dir/fake/vpilot.args"
go 9 26-online-without-microphone "${account[@]}" --launch vrc
is "each of them" grep -qxF "$dir/cfg/voice.conf" "$dir/fake/vrc.args"
touch "$dir/fake/vpilot.close" "$dir/fake/vrc.close"; sleep 2

# the sweatbox: a window of its own, which goes on when the launcher closes
sbx() { cat "$dir"/cfg/run/sbx-*."$1"; }
go 8 19-sweatbox-opened "${account[@]}" --launch sweatbox
is "the sweatbox is online" eval 'sbx json | grep -q "\"state\":\"online\""'
is "under a callsign of its own" eval 'sbx json | grep -q "\"callsign\":\"SBX1\""'
is "and has no password on its command line" bash -c "! ps -axo args | grep -v grep | grep -qF -- '$PW'"
go 3 20-sweatbox-still-open
is "the next launcher knows it, and starts no second one" test "$(pgrep -f -- "--sweatbox --quiet --config $dir/cfg" | wc -l)" -eq 1
go 5 21-map-beside-it --launch map
is "a map can be open beside it" eval 'grep -q "\"callsign\":\"OBS1\"" "$dir"/cfg/run/map-*.json && sbx json | grep -q online'
is "the launcher knows that the network has one" grep -qx 'net 1 sweatbox on' "$dir/cfg/client.conf"

# ... and what the launcher's buttons do with them. press SHOT TEXT: a click on it half way through the launcher's
# 5 seconds; 2:TEXT is the second on the screen, the sweatbox's after the map's
window() { pgrep -f -- "--$1 --quiet --config $dir/cfg --link"; }
press() { go 5 "$1" --size 920x860 --press "$2" & sleep 4; }
front() { [ "$(uname)" != Darwin ] || [ "$(lsappinfo info -only pid "$(lsappinfo front)")" = "\"pid\"=$(window "$1")" ]; }
press 22-show-sweatbox "2:$(ours gui.launcher.windows.show)"
is "Show brings the sweatbox to the front" front sweatbox
wait $! || true
press 23-show-map "$(ours gui.launcher.windows.show)"
is "and the map" front map
wait $! || true
press 24-close-sweatbox "2:$(ours gui.common.close)"
is "Close ends the sweatbox" eval '! window sweatbox'
is "whose files go with it" eval '! ls "$dir"/cfg/run/sbx-*'
is "and leaves the map" window map
wait $! || true
press 25-close-map "$(ours gui.common.close)"
is "Close ends the map" eval '! window map'
wait $! || true
# a network that is known to have none; its window finds out when that is no longer so
sed -i.bak 's/^net 1 sweatbox on$/net 1 sweatbox off/' "$dir/cfg/client.conf"
press 26-no-sweatbox "$(ours gui.launcher.windows.open_editors)"
is "the editors open where there is no sweatbox" window sweatbox
wait $! || true
go 4 27-sweatbox-after-all --size 920x860 --launch map
is "and the launcher learns from its window that there is one now" grep -qx 'net 1 sweatbox on' "$dir/cfg/client.conf"
press 28-remove "$(ours gui.launcher.remove)"
is "a network that is removed takes its map along" eval '! window map'
is "and its sweatbox" eval '! window sweatbox'
is "and their files" eval '! ls "$dir"/cfg/run/sbx-* "$dir"/cfg/run/map-*'
wait $! || true
is "and is gone from the settings" bash -c "! grep -q '^net 1 link' '$dir/cfg/client.conf'"
missing=$(ours gui.log.cannot_press text=@)
is "every button was there to be pressed" bash -c "! grep -qF -- '${missing%%@*}' '$dir/client.log'"

# one launcher: a second start hands over its link and ends
"$client" --config "$dir/cfg2" --exit-after 6 >>"$dir/client.log" 2>&1 &
first=$!
sleep 2
"$client" --config "$dir/cfg2" --url "$link" >>"$dir/client.log" 2>&1 &
second=$!
sleep 1.5
is "a second start ends at once" bash -c "! kill -0 $second"
is "its link was taken" test ! -f "$dir/cfg2/run/launcher.cmd"
is "by the first, which goes on" kill -0 "$first"
wait "$first" || true

echo "launcher: $checks checks, $fails failures; look at $dir/shots"
[ "$fails" = 0 ]
