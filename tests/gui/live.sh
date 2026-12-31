#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The sweatbox window (tests/gui/live.c) against a real openfsd with a new
# database, on free ports of this computer: make clients-check. No display.
#
#   tests/gui/live.sh [PICTURES]
# AIRPORTS=FILE: with these airports of the world in place of a few made-up ones, and ZOOM_TO=KSFO, which of them the map goes to.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
build=${BUILD:-$here/build}
t=$(mktemp -d)
pid=
over() { # the server writes files until it has ended
    if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
    rm -rf "$t"
}
trap over EXIT
read -r http udp < <(python3 -I -c '
import socket
a = socket.socket(); a.bind(("127.0.0.1", 0))
b = socket.socket(type=socket.SOCK_DGRAM); b.bind(("127.0.0.1", 0))
print(a.getsockname()[1], b.getsockname()[1])')
"$here/openfsd" --db "$t/openfsd.db" --http "127.0.0.1:$http" --v2-listen "127.0.0.1:$udp" --v2-public-host 127.0.0.1 \
    --fsd-legacy off --sweatbox on --winds-url off --airports accept-gpl-2.0 \
    --airports-file "${AIRPORTS:-$here/tests/fixtures/sweatbox/made-up.airports.bin}" >"$t/log" 2>&1 &
pid=$!
for _ in $(seq 1 100); do
    grep -q 'v2 join link: ' "$t/log" && break
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.1
done
link=$(sed -n 's/.*v2 join link: //p' "$t/log" | head -1)
[ -n "$link" ] || { cat "$t/log" >&2; echo "live.sh: the server did not start" >&2; exit 1; }
PW=$(sed -n 's/.*created administrator: CID 1, password \([^ ]*\).*/\1/p' "$t/log")
export PW
f=$here/tests/fixtures/sweatbox
mkdir "$t/home" # the window looks for X-Plane there: not in that of whoever runs this
export HOME="$t/home"
"$build/sbxlive" "$link" 1 "$f/EIDW.airport.json" "$f/EIDW.scenario.json" "$@" || { rc=$?; tail -20 "$t/log" >&2; exit "$rc"; }
