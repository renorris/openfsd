#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Conversion drill: the server is started on an older openfsd's database with
# everything against it, as a real process on real files. Whatever happens,
# the old file stays as it was, byte for byte, and the message says what to do.
#
#   tests/upgrade/convert.sh OPENFSD [OLD_FSD]
#
# OPENFSD: the new server's binary. OLD_FSD: the older release's `fsd` binary,
# for the case that it still runs (skipped without). Needs bash, sqlite3,
# python3 and sha256sum; the full-disk case also needs Linux and root (tmpfs).
set -uo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
oldfsd=${2:+$(cd "$(dirname "$2")" && pwd)/$(basename "$2")}
work=$(mktemp -d)
pids=() n_ok=0
HTTP=127.0.0.1:18080 FSD=127.0.0.1:16809
trap 'kill -9 "${pids[@]}" 2>/dev/null; umount "$work/small" 2>/dev/null; rm -rf "$work"' EXIT
fail() { for f in "$work"/log*; do echo "--- $f"; tail -n 15 "$f"; done >&2; printf 'convert drill: FAILED: %s\n' "$*" >&2; exit 1; }
ok() { n_ok=$((n_ok + 1)); printf 'ok   %s\n' "$*"; }
sum() { sha256sum "$1" | cut -d' ' -f1; }
# always in a subshell, which becomes the server: the PID to kill is its own
as=()
serve() { exec "${as[@]}" "$bin" --db "$1" --http "${2:-$HTTP}" --fsd-legacy "${3:-$FSD}" --v2-listen "${4:-127.0.0.1:16810}"; }
# said KEY [NAME=VALUE...]: a line of the log
said() { python3 "$here/tests/locale/texts.py" "server.$1" "${@:2}"; }
listening=$(said http.log.listening address=)
# started LOG PID: 0 once the server is ready, 1 when it ended instead
started() {
    local _
    for _ in $(seq 300); do
        grep -qF "$listening" "$1" && kill -0 "$2" 2>/dev/null && return 0
        kill -0 "$2" 2>/dev/null || return 1
        sleep 0.1
    done
    return 1
}
accounts() { sqlite3 "$1" 'SELECT count(*) FROM users'; }
# refused WHAT DB WANT: the server ends with a message that has WANT, and nothing changed. WANT: the key of a text
# about the file, or a regular expression.
refused() {
    local before msg
    before=$(sum "$2")
    case $3 in migrate.log.*) msg=(-F "$(said "$3" file="$2")") ;; *) msg=(-E "$3") ;; esac
    (serve "$2") >"$work/log" 2>&1
    [ $? != 0 ] || fail "$1: the server started"
    grep -q "${msg[@]}" "$work/log" || fail "$1: no message with: $3"
    [ "$(sum "$2")" = "$before" ] || fail "$1: the old file changed"
    grep -q 'old-server' < <(ls "$(dirname "$2")") && fail "$1: files were renamed"
    ok "$1"
}

# An old server's database with enough accounts for the conversion to take a moment.
sqlite3 "$work/seed.db" <"$here/tests/fixtures/legacy/v1.0-sqlite.sql"
sqlite3 "$work/seed.db" "WITH RECURSIVE n(i) AS (SELECT 100 UNION ALL SELECT i + 1 FROM n WHERE i < 30099)
    INSERT INTO users(cid, password, first_name, last_name, network_rating)
    SELECT i, (SELECT password FROM users WHERE cid = 2), 'Pilot', i, 1 FROM n; PRAGMA journal_mode = WAL;" >/dev/null
total=$(accounts "$work/seed.db")
want=$(sum "$work/seed.db")
new_dir() { rm -rf "$work/d"; mkdir "$work/d"; cp "$work/seed.db" "$work/d/openfsd.db"; }

# ---- killed at any moment ----
ms() { python3 -c 'import time; print(int(time.time() * 1000))'; }
new_dir
t0=$(ms)
serve "$work/d/openfsd.db" >"$work/log" 2>&1 &
p=$!
pids=("$p")
until [ -f "$work/d/openfsd-old-server.db" ] && [ -f "$work/d/openfsd.db" ]; do
    kill -0 "$p" 2>/dev/null || fail "the plain conversion failed"
    sleep 0.01
done
took=$(($(ms) - t0))
kill -9 "$p"
wait "$p" 2>/dev/null
new_dir
kills=0 converted=0
# 40 kills spread over a conversion, 80 around its end, where the files change names
for i in $(seq 120); do
    if [ "$i" -le 40 ]; then at=$((took * i / 40)); else at=$((took * 8 / 10 + took * 4 / 10 * (i - 40) / 80)); fi
    serve "$work/d/openfsd.db" >"$work/log" 2>&1 &
    p=$!
    pids=("$p")
    sleep "$(printf '%d.%03d' $((at / 1000)) $((at % 1000)))"
    kill -9 "$p" 2>/dev/null
    wait "$p" 2>/dev/null
    old=$work/d/openfsd-old-server.db
    [ -f "$old" ] || old=$work/d/openfsd.db
    [ "$(sum "$old")" = "$want" ] || fail "kill $i at $at ms: the old file changed"
    kills=$((kills + 1))
    # once converted, begin again: the next kills shall hit a conversion too
    if [ -f "$work/d/openfsd-old-server.db" ] && [ -f "$work/d/openfsd.db" ]; then
        [ "$(accounts "$work/d/openfsd.db")" = "$total" ] || fail "kill $i at $at ms: accounts are missing"
        converted=$((converted + 1))
        new_dir
    fi
done
[ "$converted" -gt 0 ] && [ "$converted" -lt "$kills" ] || fail "the kills missed the end of the conversion ($converted of $kills)"
serve "$work/d/openfsd.db" >"$work/log" 2>&1 &
p=$!
pids=("$p")
started "$work/log" "$p" || fail "no start after the kills"
kill "$p"
wait "$p" 2>/dev/null
[ "$(accounts "$work/d/openfsd.db")" = "$total" ] || fail "accounts are missing after the kills"
[ "$(sum "$work/d/openfsd-old-server.db")" = "$want" ] || fail "the old file changed"
[ "$(cd "$work/d" && find . | grep -cE 'converted|converting|importing|source|lock$')" = 0 ] || fail "files left over: $(ls "$work/d")"
ok "killed $kills times within ${took} ms, $converted of them after the last rename; then started: all $total accounts"

# ---- two servers at once ----
for i in $(seq 20); do
    new_dir
    serve "$work/d/openfsd.db" >"$work/log1" 2>&1 &
    p1=$!
    serve "$work/d/openfsd.db" 127.0.0.1:18081 127.0.0.1:16811 127.0.0.1:16812 >"$work/log2" 2>&1 &
    p2=$!
    pids=("$p1" "$p2")
    started "$work/log1" $p1 || fail "two at once ($i): the first did not start"
    started "$work/log2" $p2 || fail "two at once ($i): the second did not start"
    kill $p1 $p2
    wait $p1 $p2 2>/dev/null
    [ "$(grep -lF "$(said older.log.converted file="$work/d/openfsd.db" old="$work/d/openfsd-old-server.db")" "$work/log1" "$work/log2" | wc -l)" -eq 1 ] || fail "two at once ($i): not converted once"
    [ "$(sum "$work/d/openfsd-old-server.db")" = "$want" ] || fail "two at once ($i): the old file changed"
    [ ! -e "$work/d/openfsd-old-server-2.db" ] || fail "two at once ($i): converted twice"
    [ "$(accounts "$work/d/openfsd.db")" = "$total" ] || fail "two at once ($i): accounts are missing"
done
rm -f "$work/log1" "$work/log2"
ok "two servers started at once, 20 times: converted once, all accounts"

# ---- a file, or a directory, that cannot be written ----
if [ "$(id -u)" = 0 ]; then as=(setpriv --reuid=65534 --regid=65534 --clear-groups); fi
new_dir
chmod 755 "$work" "$work/d"
chmod 555 "$work/d"
refused "read-only directory" "$work/d/openfsd.db" migrate.log.cannot_convert_here
chmod 755 "$work/d"
if [ "$(id -u)" = 0 ]; then chown 65534 "$work/d"; fi
chmod 444 "$work/d/openfsd.db"
serve "$work/d/openfsd.db" >"$work/log" 2>&1 &
p=$!
pids=("$p")
started "$work/log" "$p" || fail "a read-only old file: no start"
kill "$p"
wait "$p" 2>/dev/null
[ "$(sum "$work/d/openfsd-old-server.db")" = "$want" ] || fail "a read-only old file changed"
ok "read-only file in a writable directory: only read, so it is converted"
as=()

# ---- damaged ----
new_dir
size=$(wc -c <"$work/d/openfsd.db")
head -c $((size / 2)) "$work/seed.db" >"$work/d/openfsd.db"
refused "cut off in the middle" "$work/d/openfsd.db" migrate.log.damaged
new_dir
dd if=/dev/urandom of="$work/d/openfsd.db" bs=4096 seek=20 count=40 conv=notrunc 2>/dev/null
refused "pages overwritten" "$work/d/openfsd.db" migrate.log.damaged

# ---- the disk is full ----
if [ "$(id -u)" = 0 ] && [ "$(uname)" = Linux ]; then
    mkdir "$work/small"
    seedk=$((size / 1024))
    for room in 0 64 $((seedk / 4)) $((seedk / 2)) $((seedk * 3 / 4)) $((seedk * 9 / 10)); do
        mount -t tmpfs -o "size=$((seedk + room + 8))k" tmpfs "$work/small" || fail "cannot mount a tmpfs"
        cp "$work/seed.db" "$work/small/openfsd.db" || fail "the tmpfs is too small for the old file"
        refused "disk full, ${room} KB left" "$work/small/openfsd.db" 'disk|full'
        [ "$(cd "$work/small" && find . | grep -cE 'converted|importing|source')" = 0 ] || fail "files left on the full disk: $(ls "$work/small")"
        umount "$work/small"
    done
else
    echo "skip disk full (needs Linux and root)"
fi

# ---- the old server still has it open ----
if [ -n "$oldfsd" ]; then
    new_dir
    (cd "$work/d" && DATABASE_SOURCE_NAME="openfsd.db?_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)" \
        FSD_LISTEN_ADDRS=127.0.0.1:16999 SERVICE_HTTP_LISTEN_ADDR=127.0.0.1:16998 exec "$oldfsd") >"$work/logold" 2>&1 &
    p=$!
    pids=("$p")
    for _ in $(seq 100); do (exec 3<>/dev/tcp/127.0.0.1/16999) 2>/dev/null && break; sleep 0.1; done
    kill -0 "$p" 2>/dev/null || fail "the old server did not start"
    refused "the old server still runs" "$work/d/openfsd.db" migrate.log.old_server_has_it
    kill -0 "$p" 2>/dev/null || fail "the old server ended"
    kill -9 "$p"
    wait "$p" 2>/dev/null
    serve "$work/d/openfsd.db" >"$work/log" 2>&1 &
    p=$!
    pids=("$p")
    started "$work/log" "$p" || fail "no start after the old server ended"
    kill "$p"
    wait "$p" 2>/dev/null
    [ "$(accounts "$work/d/openfsd.db")" = "$total" ] || fail "accounts are missing"
    ok "the old server stopped: converted at the next start"
else
    echo "skip the old server still runs (no old binary given)"
fi
printf 'convert drill: %s cases ok\n' "$n_ok"
