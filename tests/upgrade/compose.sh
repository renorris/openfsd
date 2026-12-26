#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Upgrade drill for the Docker Compose deployment, with the older release's
# published images: `git pull && docker compose up -d` in an old checkout
# brings every account over, never writes to the old database, does nothing
# the second time, and can be undone.
#
#   tests/upgrade/compose.sh [IMAGE]
#
# IMAGE (default: built from this tree) stands in for the published one.
# Needs docker with compose, python3 and the ports 6809, 6810/udp and 8000.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
probe() { python3 "$here/tests/upgrade/probe.py" "$@"; }
step() { printf '\n== %s\n' "$*"; }
fail() { printf 'compose drill: FAILED: %s\n' "$*" >&2; exit 1; }
image=ghcr.io/renorris/openfsd:2
unpublished=ghcr.io/renorris/openfsd:not-published
WEB=http://127.0.0.1:8000 FSD=127.0.0.1:6809
P=ofsdrill
export COMPOSE_PROJECT_NAME=$P

cleanup() {
    cd "$work/openfsd" 2>/dev/null && cp "$here/docker-compose.yml" docker-compose.yml && docker compose down -v --remove-orphans >/dev/null 2>&1
    rm -rf "$work"
}
trap cleanup EXIT

wait_web() { for _ in $(seq 60); do curl -fsS -o /dev/null "$WEB/login" 2>/dev/null && return 0; sleep 1; done; fail "no website"; }
wait_fsd() { for _ in $(seq 60); do (exec 3<>/dev/tcp/127.0.0.1/6809 && grep -q DI < <(head -c 3 <&3)) 2>/dev/null && return 0; sleep 1; done; fail "no FSD server"; }
# the old volume's files, as they are on disk
old_sums() { docker run --rm -v "${P}_sqlite:/old:ro" --entrypoint sh "$image" -c 'cd /old && sha256sum openfsd.db openfsd.db-wal 2>/dev/null'; }

step "the image"
if [ -n "${1:-}" ]; then docker tag "$1" "$image"; else docker build -q -t "$image" "$here"; fi

step "an older deployment, in use"
mkdir "$work/openfsd" && cd "$work/openfsd"
cp "$here/tests/fixtures/legacy/v1.0-docker-compose.yml" docker-compose.yml
docker compose up -d --quiet-pull
wait_web
wait_fsd
pw=$(docker logs openfsd_fsd 2>&1 | sed -n 's/^.*Password: //p' | tr -d '[:space:]')
[ -n "$pw" ] || fail "no administrator password in the old server's log"
probe seed "$work/state" "$WEB" "$pw"
probe check "$work/state" "$WEB" "$FSD"
probe add "$work/state" "$WEB" 1 "$pw" # only in SQLite's -wal when the upgrade starts

step "git pull && docker compose up -d"
cp "$here/docker-compose.yml" docker-compose.yml
docker compose up -d
wait_web
wait_fsd
before=$(old_sums)
docker compose logs --no-log-prefix fsdweb
docker compose ps --format '{{.Name}} {{.Image}} {{.Status}}'
docker ps -a --format '{{.Names}} {{.Image}}' | grep -E 'fsd-latest|web-latest' && fail "an old container is still there"
probe check "$work/state" "$WEB" "$FSD"
docker compose logs --no-log-prefix fsd | grep -F 'plaintext FSD port stays open' >/dev/null || fail "the log does not say why 6809 is open"

step "again: nothing is imported twice, accounts made since stay"
probe add "$work/state" "$WEB" 1 "$pw"
docker compose up -d
docker compose logs --no-log-prefix fsdweb | tail -n 1
docker compose restart fsd
wait_web
wait_fsd
probe check "$work/state" "$WEB" "$FSD"
[ "$(old_sums)" = "$before" ] || fail "the old database was written to"

step "closed: OPENFSD_FSD_LEGACY=off"
sed 's/# OPENFSD_FSD_LEGACY: "off"/OPENFSD_FSD_LEGACY: "off"/' "$here/docker-compose.yml" >docker-compose.yml
docker compose up -d
wait_web
probe closed "$FSD"

step "back to the older server"
cp "$here/tests/fixtures/legacy/v1.0-docker-compose.yml" docker-compose.yml
docker compose up -d
wait_web
wait_fsd
python3 - "$work/state" <<'PY' # the account made on the new server is not on the old one
import json, sys
st = json.load(open(sys.argv[1])); st["users"].pop(); json.dump(st, open(sys.argv[1], "w"))
PY
probe check "$work/state" "$WEB" "$FSD"

step "a new deployment: no classic FSD, a fresh administrator"
cp "$here/docker-compose.yml" docker-compose.yml # the old file does not know the new volume
docker compose down -v --remove-orphans >/dev/null 2>&1
docker compose up -d
wait_web
docker compose logs --no-log-prefix fsdweb | tail -n 1
probe closed "$FSD"
first=$(python3 "$here/tests/locale/texts.py" server.log.created_administrator password=@)
docker compose logs --no-log-prefix fsd | grep -F "${first%%@*}" >/dev/null || fail "no administrator"

step "no image that can be pulled: built from the checkout"
docker compose down -v >/dev/null 2>&1
if git -C "$here" rev-parse HEAD >/dev/null 2>&1; then
    git -C "$here" ls-files -z | tar -C "$here" --null -T - -cf - | tar -xf - # what `git pull` brings, nothing else
else
    cp -a "$here/." .
fi
sed "s|image: $image|image: $unpublished|" "$here/docker-compose.yml" >docker-compose.yml
docker compose up -d
wait_web
docker ps --format '{{.Names}} {{.Image}}' | grep -Fx "openfsd $unpublished" >/dev/null || fail "not built from the checkout"
docker compose down -v >/dev/null 2>&1
docker rmi "$unpublished" >/dev/null
cp "$here/docker-compose.yml" docker-compose.yml

step "an old database that cannot be read stops the start instead of being skipped"
docker compose down -v >/dev/null 2>&1
docker run --rm --user 0 -v "${P}_sqlite:/old" --entrypoint sh "$image" -c 'printf "SQLite format 3\0broken" >/old/openfsd.db'
docker compose up -d && fail "started with an unreadable old database"
docker compose logs --no-log-prefix fsdweb | tail -n 2

printf '\ncompose drill: ok\n'
