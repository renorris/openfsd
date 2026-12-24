#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Export an earlier openfsd release's data for `openfsd migrate`.
#
#   tools/legacy-export.sh postgres [psql options] DBNAME   > export.jsonl   # v1.0 betas on PostgreSQL
#   tools/legacy-export.sh mysql    [mysql options] DBNAME  > export.jsonl   # v0.1-alpha
#   tools/legacy-export.sh rqlite   URL [curl options]      > backup.db      # Go dev line on rqlite
#
#   openfsd migrate --db openfsd.db export.jsonl
#
# SQLite deployments (v1.0, the dev line) need no export: migrate reads the
# database file directly. PSQL, MYSQL and CURL override the client commands,
# for example to run them inside the database's container:
#
#   PSQL="docker exec -i openfsd_db psql" tools/legacy-export.sh postgres -U postgres openfsd
#
# Output is one JSON object per line: a header, then users and settings.
# Nothing is written to the source database.
set -eu

usage() {
    sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//' >&2
    exit 2
}

[ $# -ge 1 ] || usage
kind=$1
shift

case $kind in
postgres)
    [ $# -ge 1 ] || usage
    # to_jsonb(u) carries whichever columns this release's users table has.
    # The export is UTF-8 whatever the database or the terminal is set to.
    ${PSQL:-psql} -X -q -A -t -v ON_ERROR_STOP=1 "$@" <<'SQL'
\encoding UTF8
SELECT json_build_object('openfsd_export', 1, 'source', 'openfsd v1.0 (PostgreSQL)');
SELECT jsonb_build_object('type', 'user') || to_jsonb(u) FROM users u ORDER BY cid;
SELECT json_build_object('type', 'config', 'key', key, 'value', value) FROM config ORDER BY key;
SQL
    ;;
mysql)
    [ $# -ge 1 ] || usage
    # v0.1 kept a web password and an FSD password; migrate picks one (--password).
    # Without the character set, a client in a container writes "Zo?" for "Zoë".
    ${MYSQL:-mysql} --default-character-set=utf8mb4 --batch --raw --skip-column-names "$@" <<'SQL'
SELECT JSON_OBJECT('openfsd_export', 1, 'source', 'openfsd v0.1 (MySQL)');
SELECT JSON_OBJECT('type', 'user', 'cid', cid, 'password', password, 'fsd_password', fsd_password,
                   'first_name', first_name, 'last_name', last_name, 'email', email,
                   'network_rating', network_rating, 'pilot_rating', pilot_rating,
                   'created_at', UNIX_TIMESTAMP(created_at), 'updated_at', UNIX_TIMESTAMP(updated_at))
FROM users ORDER BY cid;
SQL
    ;;
rqlite)
    [ $# -ge 1 ] || usage
    url=${1%/}
    shift
    # A consistent SQLite copy of the whole cluster's database.
    ${CURL:-curl} -fsS "$@" "$url/db/backup"
    ;;
*)
    usage
    ;;
esac
