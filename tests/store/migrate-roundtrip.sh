#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Migration round trip through the CLI: SQLite -> PostgreSQL -> SQLite must
# give back exactly the same rows, table for table.
#
#   make PG=1 && make PG=1 build/pg/store-writer
#   STORE_URL='postgresql://openfsd:PASSWORD@HOST:5432/openfsd_test' sh tests/store/migrate-roundtrip.sh
#
# The PostgreSQL side is a fresh schema in STORE_URL's database (created
# here, dropped at the end), so that database may hold other data. Needs
# python3 (its sqlite3 module compares the two files).
#   OPENFSD   a PG=1 build of openfsd          (default ./openfsd)
#   WRITER    store-writer from the same build (default build/pg/store-writer)
set -eu

: "${STORE_URL:?set STORE_URL}"
OPENFSD=${OPENFSD:-./openfsd}
WRITER=${WRITER:-build/pg/store-writer}
SCHEMA=${SCHEMA:-ofsd_roundtrip_$$}
DIR=$(mktemp -d "${TMPDIR:-/tmp}/store-roundtrip.XXXXXX")

cleanup() {
    "$WRITER" drop "$STORE_URL" "$SCHEMA" >/dev/null 2>&1 || true
    rm -rf "$DIR"
}
trap cleanup EXIT

case "$STORE_URL" in
*\?*) TARGET="$STORE_URL&options=-csearch_path%3D$SCHEMA" ;;
*) TARGET="$STORE_URL?options=-csearch_path%3D$SCHEMA" ;;
esac

echo "roundtrip: filling a.db"
"$WRITER" fill "$DIR/a.db" -
"$WRITER" write "$DIR/a.db" - 2 2 "$DIR/acks" >/dev/null
"$WRITER" init "$STORE_URL" "$SCHEMA"
echo "roundtrip: a.db -> PostgreSQL"
"$OPENFSD" migrate --db "$TARGET" "$DIR/a.db"
echo "roundtrip: PostgreSQL -> b.db"
"$OPENFSD" migrate --db "$DIR/b.db" "$TARGET"
echo "roundtrip: comparing a.db and b.db"
python3 - "$DIR/a.db" "$DIR/b.db" <<'PY'
import sqlite3, sys
a, b = (sqlite3.connect(p) for p in sys.argv[1:3])
def tables(c):
    return sorted(r[0] for r in c.execute(
        "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'"))
ta, tb = tables(a), tables(b)
assert ta == tb, (ta, tb)
assert a.execute("PRAGMA user_version").fetchone() == b.execute("PRAGMA user_version").fetchone()
total = 0
for t in ta:
    q = f"SELECT * FROM {t} ORDER BY 1"
    ra, rb = a.execute(q).fetchall(), b.execute(q).fetchall()
    if ra != rb:
        sys.exit(f"roundtrip: FAIL: table {t} differs ({len(ra)} rows vs {len(rb)})")
    print(f"  {t}: {len(ra)} rows identical")
    total += len(ra)
assert total > 0
print("roundtrip: PASS: SQLite -> PostgreSQL -> SQLite gave back every row unchanged")
PY
