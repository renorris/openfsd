#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Storage failover drill: no acknowledged write may be lost when a database
# node dies mid-run.
#
# A write loop (tests/store/store_writer.c) writes through openfsd's store
# interface from several threads and records every write the store
# acknowledged. Part-way through, one node is killed with SIGKILL; later it
# is restarted. When the loop ends, every acknowledged write must be
# readable. Writes that failed are counted but not checked: the store said
# it could not tell whether they applied.
#
# Run from the repository root on a host that can kill and restart a node,
# for example a 3-node, RF3 YugabyteDB cluster:
#
#   make PG=1 build/pg/store-writer
#   STORE_URL='postgresql://openfsd:PASSWORD@127.0.0.2:5433,127.0.0.3:5433,127.0.0.4:5433/openfsd_test?target_session_attrs=any' \
#   KILL_CMD='yugabyted-kill-node 2' RESTART_CMD='yugabyted-start-node 2' \
#   sh tests/store/failover.sh
#
# (KILL_CMD and RESTART_CMD are whatever kills -9 and restarts one node on
# your setup; docs/storage.md shows a yugabyted example.)
#
# Environment:
#   STORE_URL      database to write to. List every node (a multi-host URL),
#                  so the store can reconnect to a live one.      (required)
#   KILL_CMD       command that kill -9s one node                 (required)
#   RESTART_CMD    command that brings the node back              (required)
#   WRITER         store-writer binary       (default build/pg/store-writer)
#   SECONDS_TOTAL  length of the write loop          (default 60)
#   KILL_AT        seconds after the first acknowledged write to kill
#                                                    (default 15)
#   DOWN_FOR       seconds the node stays down       (default 15)
#   THREADS        writer threads                    (default 4)
#   SCHEMA         schema written into, created and then dropped
#                                         (default ofsd_failover_<pid>)
set -eu

: "${STORE_URL:?set STORE_URL}"
: "${KILL_CMD:?set KILL_CMD}"
: "${RESTART_CMD:?set RESTART_CMD}"
WRITER=${WRITER:-build/pg/store-writer}
SECONDS_TOTAL=${SECONDS_TOTAL:-60}
KILL_AT=${KILL_AT:-15}
DOWN_FOR=${DOWN_FOR:-15}
THREADS=${THREADS:-4}
SCHEMA=${SCHEMA:-ofsd_failover_$$}
ACK=$(mktemp "${TMPDIR:-/tmp}/store-acks.XXXXXX")

cleanup() {
    "$WRITER" drop "$STORE_URL" "$SCHEMA" >/dev/null 2>&1 || true
    rm -f "$ACK"
}
trap cleanup EXIT

echo "failover: writing for ${SECONDS_TOTAL}s with $THREADS threads into schema $SCHEMA"
"$WRITER" write "$STORE_URL" "$SCHEMA" "$SECONDS_TOTAL" "$THREADS" "$ACK" &
pid=$!
# The clock starts at the first acknowledged write: creating and migrating a
# new schema takes a minute or more on YugabyteDB.
waited=0
while [ ! -s "$ACK" ] && kill -0 "$pid" 2>/dev/null && [ "$waited" -lt 600 ]; do
    sleep 1
    waited=$((waited + 1))
done
echo "failover: first write acknowledged after ${waited}s"
sleep "$KILL_AT"
before=$(wc -l <"$ACK")
echo "failover: $before writes acknowledged so far; killing a node"
sh -c "$KILL_CMD"
sleep "$DOWN_FOR"
during=$(wc -l <"$ACK")
echo "failover: $((during - before)) writes acknowledged while the node was down; restarting it"
sh -c "$RESTART_CMD"
if ! wait "$pid"; then
    echo "failover: FAIL: the write loop failed"
    exit 1
fi
echo "failover: $(wc -l <"$ACK") writes acknowledged in total; verifying"
if "$WRITER" verify "$STORE_URL" "$SCHEMA" "$ACK"; then
    echo "failover: PASS: no acknowledged write was lost"
else
    echo "failover: FAIL: acknowledged writes are missing"
    exit 1
fi
