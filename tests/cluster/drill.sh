#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Cluster failure drills with real processes (docs/clustering.md, "Failure
# drills"). Each scenario founds a fresh group, writes through it
# continuously with build/cluster-driver, injects one failure, heals it, and
# then checks that every acknowledged write is on every member and that the
# members' copies are identical. The driver's longest gap between two
# acknowledged writes is the outage a client saw.
#
#   tests/cluster/drill.sh SCENARIO...      (or: all)
#
# Scenarios:
#   kill-leader      kill -9 the leader, restart it 10 s later; a flight plan prefiled on the
#                    leader before the kill is read back from every member afterwards
#   kill-follower    kill -9 a follower, restart it 10 s later
#   pause-leader     SIGSTOP the leader for 10 s, then SIGCONT
#   partition-leader drop the leader's cluster traffic with nftables for 10 s (sudo)
#   disk-loss        kill -9 a follower, wipe its directory, rejoin it under a new id
#   spare            3 voters + 1 spare (--cluster-spare-after 10s): kill -9 a voter, the spare
#                    takes its vote, then a second voter may die and the group still writes
#   witness          2 voters + 1 witness: kill -9 the leader (the witness keeps the majority);
#                    then kill the witness too: read-only (probe, /readyz), then recover
#   readonly         3 voters: kill -9 two of them: read-only on the survivor, then recover
#   seed             a single server with data (SEED_USERS accounts, settings, flight plans, bans...)
#                    -> `openfsd cluster seed` -> a 3-voter group (same v2 key and join link on node 1);
#                    every member's tables equal the source; kill -9 the leader under writes; then a
#                    member's backup runs as a single server again, and (PG_URL set, PG=1 build)
#                    goes to PostgreSQL with `openfsd migrate`, and a group is seeded from there
#
# Environment:
#   BIN (./openfsd), DRV (build/cluster-driver), BASE (/tmp/ofsd-drill), PORT0 (27100: cluster
#     ports PORT0+n, HTTP +1000, FSD +2000, v2 +3000),
#   IP (127.0.0.1): the address local nodes listen on,
#   REMOTE=user@host REMOTE_IP=ip REMOTE_DIR=dir: run node 3 there (cross-machine partitions;
#     REMOTE_DIR holds a build of the same tree, REMOTE_KEY the ssh key; set IP to this
#     machine's address). partition-leader then makes node 3 the leader and cuts it off.
#   DUR (30): seconds of writes per scenario; FAULT_AT (6); HEAL_AFTER (10);
#   ATTEMPT_MS (500): the driver gives up on a member after this long and tries the next, so a
#     measured gap includes up to this much client-side detection time.
#   SEED_USERS (50000): accounts in the seed scenario's single server; PG_URL: a PostgreSQL
#     database for its last steps (BIN and DRV of a PG=1 build: ./openfsd, build/pg/cluster-driver).
#
# Nothing is left behind: nodes are stopped and nftables rules removed on exit.
set -u
BIN=${BIN:-./openfsd}
DRV=${DRV:-build/cluster-driver}
BASE=${BASE:-/tmp/ofsd-drill}
PORT0=${PORT0:-27100}
IP=${IP:-127.0.0.1}
DUR=${DUR:-30}
FAULT_AT=${FAULT_AT:-6}
HEAL_AFTER=${HEAL_AFTER:-10}
REMOTE=${REMOTE:-}
REMOTE_IP=${REMOTE_IP:-}
REMOTE_DIR=${REMOTE_DIR:-}
REMOTE_KEY=${REMOTE_KEY:-}
NFT_TABLE=ofsd_drill
RESULTS=${RESULTS:-$BASE/results.txt}

SSH=(ssh -o BatchMode=yes -o StrictHostKeyChecking=accept-new)
[ -n "$REMOTE_KEY" ] && SSH+=(-i "$REMOTE_KEY")

declare -A ROLE PIDS
NODES=()
CID=""
PEERS=""

log() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*"; }
is_remote() { [ -n "$REMOTE" ] && [ "$1" = 3 ]; }
node_ip() { if is_remote "$1"; then echo "$REMOTE_IP"; else echo "$IP"; fi; }
cport() { echo $((PORT0 + $1)); }
hport() { echo $((PORT0 + 1000 + $1)); }
fport() { echo $((PORT0 + 2000 + $1)); }
vport() { echo $((PORT0 + 3000 + $1)); }
ndir() { echo "$BASE/$CID/n$1"; }

rsh() { "${SSH[@]}" "$REMOTE" "$@"; }

node_key() { # id -> public key (creates the key)
    local n=$1
    if is_remote "$n"; then
        rsh "mkdir -p $(ndir "$n") && chmod 700 $(ndir "$n") && cd $REMOTE_DIR && ./openfsd cluster key --cluster-dir $(ndir "$n")"
    else
        mkdir -p "$(ndir "$n")" && chmod 700 "$(ndir "$n")"
        "$BIN" cluster key --cluster-dir "$(ndir "$n")"
    fi
}

# setup CID "1:voter 2:voter 3:witness ..."
setup() {
    CID=$1
    shift
    KEYNODE=1
    NODES=()
    PEERS=""
    rm -rf "${BASE:?}/$CID"
    is_remote 3 && rsh "rm -rf $BASE/$CID"
    for spec in "$@"; do
        local n=${spec%%:*} r=${spec#*:}
        ROLE[$n]=$r
        NODES+=("$n")
        local k
        k=$(node_key "$n") || { log "no key for node $n"; exit 1; }
        PEERS+="${PEERS:+,}$n@$(node_ip "$n"):$(cport "$n")#$k/$r"
    done
}

start() { # id [extra flags...]
    local n=$1
    shift
    local web=(--fsd "$(node_ip "$n"):$(fport "$n")" --http "$(node_ip "$n"):$(hport "$n")"
        --v2-listen "$(node_ip "$n"):$(vport "$n")" --v2-key "$(ndir "$n")/v2.key")
    local args=(--cluster-id "$CID" --node-id "$n" --peers "$PEERS" --cluster-dir "$(ndir "$n")" "${web[@]}" "$@")
    if is_remote "$n"; then
        PIDS[$n]=$(rsh "cd $REMOTE_DIR && (nohup ./openfsd ${args[*]} >> $(ndir "$n")/log 2>&1 < /dev/null & echo \$!)")
    else
        "$BIN" "${args[@]}" >> "$(ndir "$n")/log" 2>&1 &
        PIDS[$n]=$!
        disown "${PIDS[$n]}"
    fi
}

sig() { # signal id
    local p=${PIDS[$2]:-}
    [ -n "$p" ] || return 0
    if is_remote "$2"; then rsh "kill -$1 $p" 2>/dev/null; else kill "-$1" "$p" 2>/dev/null; fi
}

stop_all() {
    local n
    for n in "${!PIDS[@]}"; do sig CONT "$n"; sig KILL "$n"; done
    PIDS=()
}

readyz() { curl -s -m 2 "http://$(node_ip "$1"):$(hport "$1")/readyz"; }

leader() { # the leader as the first answering full member sees it (0: none)
    local n l
    for n in "$@"; do
        [ "${ROLE[$n]}" = witness ] && continue
        l=$(readyz "$n" | jq -r '.cluster.leader // empty' 2>/dev/null)
        if [ -n "$l" ] && [ "$l" != 0 ]; then echo "$l"; return; fi
    done
    echo 0
}

wait_leader() { # [nodes...]: wait up to 20 s
    local i l
    for i in $(seq 1 100); do
        l=$(leader "${@:-${NODES[@]}}")
        [ "$l" != 0 ] && { echo "$l"; return 0; }
        sleep 0.2
    done
    echo 0
    return 1
}

# The admin commands and the driver authenticate with a member's key: node
# KEYNODE's (a member whose directory is not wiped).
KEYNODE=1
cli() { "$BIN" cluster "$@" --cluster-id "$CID" --peers "$PEERS" --cluster-key "$(ndir "$KEYNODE")/node.key"; }
drv() { "$DRV" "$1" --cluster-id "$CID" --peers "$PEERS" --cluster-key "$(ndir "$KEYNODE")/node.key" "${@:2}"; }
now_ms() { echo $(($(date +%s%N) / 1000000)); }

# Write for DUR seconds in the background; the scenario injects faults meanwhile.
writer_start() { drv write --duration "$DUR" --acked "$BASE/$CID/acked" --attempt-ms "${ATTEMPT_MS:-500}" > "$BASE/$CID/writer.out" 2>&1 & WRITER=$!; }
writer_end() {
    wait "$WRITER"
    cat "$BASE/$CID/writer.out" | sed 's/^/    writer: /'
}

verify() { # [extra driver args]
    local out
    sleep 3 # let every member apply the last entries
    out=$(drv verify --acked "$BASE/$CID/acked" "$@")
    echo "$out" | grep -v digest | sed 's/^/    /'
    echo "$out" | grep -q 'VERIFY OK'
}

record() { # scenario result
    local gap
    gap=$(grep -o 'longest gap [0-9]* ms' "$BASE/$CID/writer.out" | grep -o '[0-9]*')
    printf '%-18s %-6s longest write gap %s ms; %s\n' "$1" "$2" "${gap:-?}" "$(grep -o 'acked [0-9]* writes' "$BASE/$CID/writer.out")" | tee -a "$RESULTS"
}

nft_isolate() { # id: drop the node's cluster traffic both ways
    local n=$1 p
    p=$(cport "$n")
    local cmd="sudo nft add table inet $NFT_TABLE; sudo nft 'add chain inet $NFT_TABLE in { type filter hook input priority -10; }'; sudo nft 'add chain inet $NFT_TABLE out { type filter hook output priority -10; }'; sudo nft add rule inet $NFT_TABLE in udp dport $p drop; sudo nft add rule inet $NFT_TABLE in udp sport $p drop; sudo nft add rule inet $NFT_TABLE out udp sport $p drop; sudo nft add rule inet $NFT_TABLE out udp dport $p drop"
    if is_remote "$n"; then rsh "$cmd"; else bash -c "$cmd"; fi
}
nft_clear() {
    sudo nft delete table inet $NFT_TABLE 2>/dev/null
    [ -n "$REMOTE" ] && rsh "sudo nft delete table inet $NFT_TABLE 2>/dev/null"
    return 0
}

cleanup() { nft_clear; stop_all; }
trap cleanup EXIT

founding() { # start every node with --cluster-bootstrap [extra flags]
    local n
    for n in "${NODES[@]}"; do start "$n" --cluster-bootstrap "$@"; done
    wait_leader > /dev/null || { log "no leader"; return 1; }
    sleep 1
}

# Flight plans through the HTTP API (as the administrator the founding node created).
admin_pw() { grep -ho 'created administrator: CID 1, password [^ ]*' "$BASE/$CID"/n*/log 2>/dev/null | head -1 | awk '{print $NF}'; }
api_token() { # node
    curl -s -m 5 -H 'Content-Type: application/json' -d "{\"cid\":1,\"password\":\"$(admin_pw)\"}" \
        "http://$(node_ip "$1"):$(hport "$1")/api/v1/auth/login" | jq -r '.data.access_token // empty'
}
plan_put() { # node callsign route
    local t
    t=$(api_token "$1")
    [ -n "$t" ] || return 1
    curl -s -m 5 -H "Authorization: Bearer $t" -H 'Content-Type: application/json' \
        -d "{\"callsign\":\"$2\",\"flight_rules\":\"I\",\"departure\":\"EGLL\",\"arrival\":\"KJFK\",\"route\":\"$3\"}" \
        "http://$(node_ip "$1"):$(hport "$1")/api/v1/flightplans" | jq -e '.data.revision >= 1' > /dev/null
}
plan_route() { # node callsign -> the stored route
    local t
    t=$(api_token "$1")
    curl -s -m 5 -H "Authorization: Bearer $t" "http://$(node_ip "$1"):$(hport "$1")/api/v1/flightplans/$2" |
        jq -r '.data.route // empty'
}
plans_check() { # callsign route: every node answers it
    local n r ok=0
    for n in "${NODES[@]}"; do
        r=$(plan_route "$n" "$1")
        if [ "$r" = "$2" ]; then echo "    flight plan $1 on node $n: $r"; else echo "    flight plan $1 on node $n: '$r' (want '$2')"; ok=1; fi
    done
    return $ok
}

one_follower() { local n; for n in "${NODES[@]}"; do [ "$n" != "$1" ] && [ "${ROLE[$n]}" = voter ] && { echo "$n"; return; }; done; }

# ---- scenarios ----

s_kill_leader() {
    setup kill-leader 1:voter 2:voter 3:voter
    founding || return 1
    writer_start
    sleep "$FAULT_AT"
    local l pl=0
    l=$(leader "${NODES[@]}")
    plan_put "$l" DRILL1 "DCT CPT UL9" || { log "prefiling on the leader failed"; pl=1; }
    log "kill -9 leader $l"
    sig KILL "$l"
    sleep "$HEAL_AFTER"
    log "restart $l"
    start "$l"
    writer_end
    verify && plans_check DRILL1 "DCT CPT UL9" && [ $pl = 0 ]
}

s_kill_follower() {
    setup kill-follower 1:voter 2:voter 3:voter
    founding || return 1
    writer_start
    sleep "$FAULT_AT"
    local f
    f=$(one_follower "$(leader "${NODES[@]}")")
    log "kill -9 follower $f"
    sig KILL "$f"
    sleep "$HEAL_AFTER"
    log "restart $f"
    start "$f"
    writer_end
    verify
}

s_pause_leader() {
    setup pause-leader 1:voter 2:voter 3:voter
    founding || return 1
    writer_start
    sleep "$FAULT_AT"
    local l
    l=$(leader "${NODES[@]}")
    log "SIGSTOP leader $l"
    sig STOP "$l"
    sleep "$HEAL_AFTER"
    log "SIGCONT $l"
    sig CONT "$l"
    writer_end
    verify
}

s_partition_leader() {
    setup partition-leader 1:voter 2:voter 3:voter
    founding || return 1
    if [ -n "$REMOTE" ]; then # cut the other machine off: make node 3 the leader first
        log "transfer leadership to node 3 on $REMOTE_IP: $(cli transfer 3 2>&1)"
        for _ in $(seq 1 50); do [ "$(leader 1 2 3)" = 3 ] && break; sleep 0.2; done
    fi
    writer_start
    sleep "$FAULT_AT"
    local l
    l=$(leader "${NODES[@]}")
    log "partition leader $l (nftables)"
    nft_isolate "$l"
    sleep 4
    log "isolated node $l sees: $(readyz "$l" | jq -c '{ready,cluster}')"
    sleep $((HEAL_AFTER - 4))
    log "heal"
    nft_clear
    writer_end
    verify
}

s_disk_loss() {
    setup disk-loss 1:voter 2:voter 3:voter
    founding || return 1
    writer_start
    sleep "$FAULT_AT"
    local f nid key
    KEYNODE=$(leader "${NODES[@]}")
    f=$(one_follower "$KEYNODE")
    log "kill -9 follower $f and wipe its directory"
    sig KILL "$f"
    rm -rf "$(ndir "$f")"
    log "remove $f: $(cli remove "$f" 2>&1)"
    nid=$((f + 10))
    key=$(node_key "$nid")
    ROLE[$nid]=voter
    NODES+=("$nid")
    PEERS+=",$nid@$(node_ip "$nid"):$(cport "$nid")#$key/voter"
    log "add $nid: $(cli add "$nid@$(node_ip "$nid"):$(cport "$nid")#$key/voter" 2>&1)"
    start "$nid"
    writer_end
    sleep 5
    cli status --node "$(leader 1 2 3 "$nid")" | jq -c '[.members[] | {id, raft, match}]' | sed 's/^/    status: /'
    verify --nodes "$(printf '%s,' "${NODES[@]}" | sed "s/\\b$f,//; s/,$//")"
}

s_spare() {
    setup spare 1:voter 2:voter 3:voter 4:spare
    founding --cluster-spare-after 10s || return 1
    writer_start
    sleep "$FAULT_AT"
    local l f t0 t1 g
    l=$(leader 1 2 3)
    f=$(one_follower "$l")
    log "kill -9 voter $f (spare promotion after 10 s)"
    sig KILL "$f"
    t0=$(now_ms)
    for _ in $(seq 1 150); do
        if cli status --node "$l" 2>/dev/null | jq -e '.members[] | select(.id == 4 and .raft == "voter")' > /dev/null; then break; fi
        sleep 0.2
    done
    t1=$(now_ms)
    log "spare 4 is a voter $((t1 - t0)) ms after the kill (threshold 10 s)"
    printf '%-18s        spare promoted %d ms after its voter died (threshold 10000 ms)\n' spare $((t1 - t0)) >> "$RESULTS"
    for _ in $(seq 1 50); do
        if cli status --node "$l" 2>/dev/null | jq -e ".members[] | select(.id == $f and .raft == \"learner\")" > /dev/null; then break; fi
        sleep 0.2
    done
    log "dead voter $f demoted to a spare $(($(now_ms) - t0)) ms after the kill"
    cli status --node "$l" | jq -c '[.members[] | {id, role, raft}]' | sed 's/^/    status: /'
    g=$(one_follower "$l")
    [ "$g" = "$f" ] && g=$(for n in 1 2 3; do [ "$n" != "$l" ] && [ "$n" != "$f" ] && echo "$n"; done)
    log "kill -9 a second original voter $g: leader $l + node 4 are still a majority"
    sig KILL "$g"
    writer_end
    verify --nodes "$l,4"
}

s_witness() {
    setup witness 1:voter 2:voter 3:witness
    founding || return 1
    writer_start
    sleep "$FAULT_AT"
    local l o
    l=$(leader 1 2)
    o=$((3 - l))
    log "kill -9 leader $l: $o + the witness elect"
    sig KILL "$l"
    sleep "$HEAL_AFTER"
    log "kill -9 the witness too: $o alone is read-only"
    sig KILL 3
    sleep 5
    log "node $o readyz: $(readyz "$o" | jq -c '{ready,cluster,reasons}')"
    drv probe --node "$o" | sed 's/^/    probe: /'
    log "restart $l and the witness"
    start "$l"
    start 3
    writer_end
    verify --nodes "1,2"
}

s_readonly() {
    setup readonly 1:voter 2:voter 3:voter
    founding || return 1
    local l a b
    l=$(leader 1 2 3)
    a=$(one_follower "$l")
    b=$(for n in 1 2 3; do [ "$n" != "$l" ] && [ "$n" != "$a" ] && echo "$n"; done)
    writer_start
    sleep "$FAULT_AT"
    log "kill -9 $l and $a: $b is alone"
    sig KILL "$l"
    sig KILL "$a"
    sleep 5
    log "node $b readyz: $(readyz "$b" | jq -c '{ready,cluster,reasons}')"
    drv probe --node "$b" | sed 's/^/    probe: /'
    log "API login on $b: $(curl -s -m 10 -w ' (HTTP %{http_code})' -H 'Content-Type: application/json' \
        -d '{"cid":1,"password":"not-the-password"}' "http://$(node_ip "$b"):$(hport "$b")/api/v1/auth/login")"
    sleep 4
    log "restart $l and $a"
    start "$l"
    start "$a"
    writer_end
    verify
}

# ---- seed: from a single server to a group and back ----

vport() { echo $((PORT0 + 3000 + $1)); }

# A single server (no cluster flags) on database $2, ports of id $1, v2 key $3.
start_single() {
    local n=$1 db=$2 key=$3
    mkdir -p "$BASE/$CID/s$n"
    "$BIN" --db "$db" --v2-key "$key" --fsd "$IP:$(fport "$n")" --http "$IP:$(hport "$n")" \
        --v2-listen "$IP:$(vport "$n")" --v2-public-host "$IP" >> "$BASE/$CID/s$n/log" 2>&1 &
    PIDS[$n]=$!
    disown "${PIDS[$n]}"
}

stop_wait() { # id: SIGTERM, wait up to 30 s for the process to end
    local p=${PIDS[$1]:-} i
    [ -n "$p" ] || return 0
    kill -TERM "$p" 2>/dev/null
    for i in $(seq 1 150); do kill -0 "$p" 2>/dev/null || break; sleep 0.2; done
    kill -KILL "$p" 2>/dev/null
    unset "PIDS[$1]"
}

wait_ready() { # id: /readyz 200 within 30 s
    local i
    for i in $(seq 1 150); do
        [ "$(readyz "$1" | jq -r '.ready // empty' 2>/dev/null)" = true ] && return 0
        sleep 0.2
    done
    return 1
}

api_login() { # id cid: HTTP status of an API login with the generated password
    curl -s -m 10 -o /dev/null -w '%{http_code}' -H 'Content-Type: application/json' \
        -d "{\"cid\":$2,\"password\":\"drill-password\"}" "http://$(node_ip "$1"):$(hport "$1")/api/v1/auth/login"
}

quoted() { # run a command, indent its output, keep its status
    local out rc
    out=$("$@" 2>&1)
    rc=$?
    [ -n "$out" ] && printf '%s\n' "$out" | sed 's/^/    /'
    return $rc
}

join_link() { grep -o 'v2 join link: [^ ]*' "$1" | tail -1 | sed 's/^v2 join link: //'; }

same_digest() { # file file [tables to skip]: 0 if every other table matches
    local skip=${3:-NONE}
    if diff <(grep -vE "^($skip) " "$1") <(grep -vE "^($skip) " "$2") > /dev/null; then return 0; fi
    diff <(grep -vE "^($skip) " "$1") <(grep -vE "^($skip) " "$2") | sed 's/^/    differs: /'
    return 1
}

all_voters() { # leader: every member a voter and caught up
    cli status --node "$1" 2>/dev/null |
        jq -e '(.members | length) == 3 and all(.members[]; .raft == "voter" and .match == $c)' \
            --argjson c "$(cli status --node "$1" 2>/dev/null | jq '.commit')" > /dev/null 2>&1
}

s_seed() {
    setup seed 1:voter 2:voter 3:voter
    local sd="$BASE/$CID/single" db v2key link0 link1 l t0 t1 n ok=0 m back
    local users=${SEED_USERS:-50000}
    mkdir -p "$sd"
    db="$sd/openfsd.db"
    v2key="$sd/openfsd-v2.key"

    log "single server: $users accounts, settings, sessions, tokens, flight plans, sectors, bookings, bans, blocks, audit"
    quoted "$DRV" gen --db "$db" --users "$users" || return 1
    ROLE[9]=single
    start_single 9 "$db" "$v2key"
    wait_ready 9 || { log "single server not ready"; return 1; }
    link0=$(join_link "$BASE/$CID/s9/log")
    log "single server ready; join link $link0; API login: $(api_login 9 1000001)"
    stop_wait 9
    "$DRV" digest-db --db "$db" > "$BASE/$CID/source.dig" || return 1

    log "seed node 1 from the single server's database"
    t0=$(now_ms)
    local timer=()
    if [ -x /usr/bin/time ]; then
        timer=(/usr/bin/time -f 'seed: %e s, max RSS %M KiB')
    elif command -v python3 > /dev/null; then # elapsed time and peak memory of the child
        timer=(python3 -c 'import resource, subprocess, sys, time
t = time.time(); rc = subprocess.call(sys.argv[1:])
print("seed: %.2f s, max RSS %d KiB" % (time.time() - t, resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss))
sys.exit(rc)')
    fi
    quoted "${timer[@]}" "$BIN" cluster seed "$db" --cluster-id "$CID" --node-id 1 --peers "$PEERS" \
        --cluster-dir "$(ndir 1)" || return 1
    t1=$(now_ms)
    printf '%-18s        seeded %s accounts in %d ms\n' seed "$users" $((t1 - t0)) >> "$RESULTS"
    if "$BIN" cluster seed "$db" --cluster-id "$CID" --node-id 1 --peers "$PEERS" --cluster-dir "$(ndir 1)" \
        > /dev/null 2>&1; then
        log "FAIL: a second seed of node 1 was accepted"
        return 1
    fi
    log "a second seed of node 1 is refused"

    log "start node 1 (its old v2 key and port: the old join link) and nodes 2, 3 (empty, no bootstrap)"
    t0=$(now_ms)
    local -A args
    args[1]="--cluster-bootstrap --v2-key $v2key --v2-listen $IP:$(vport 9) --v2-public-host $IP"
    args[2]="--v2-listen $IP:$(vport 2)"
    args[3]="--v2-listen $IP:$(vport 3)"
    for n in 1 2 3; do
        # shellcheck disable=SC2086 # word splitting of the flags is meant
        start "$n" ${args[$n]}
    done
    l=$(wait_leader) || { log "no leader"; return 1; }
    for _ in $(seq 1 150); do all_voters "$l" && break; sleep 0.2; done
    all_voters "$l" || { log "members did not all become voters"; cli status --node "$l"; return 1; }
    t1=$(now_ms)
    log "3 voters, caught up, $((t1 - t0)) ms after the start; leader $l"
    printf '%-18s        group of 3 voters caught up %d ms after the seeded node started\n' seed $((t1 - t0)) >> "$RESULTS"
    link1=$(join_link "$(ndir 1)/log")
    if [ "$link1" = "$link0" ]; then log "node 1 serves the old join link: $link1"; else log "FAIL: join link $link1 != $link0"; return 1; fi
    for n in 1 2 3; do
        drv digest --node "$n" > "$BASE/$CID/n$n.dig" || return 1
        if same_digest "$BASE/$CID/source.dig" "$BASE/$CID/n$n.dig"; then log "node $n: every table equals the source"; else log "FAIL: node $n differs"; ok=1; fi
    done
    [ $ok = 0 ] || return 1
    log "API login on node 3: $(api_login 3 1000002)"

    writer_start
    sleep "$FAULT_AT"
    local old
    old=$(leader "${NODES[@]}")
    log "kill -9 leader $old"
    sig KILL "$old"
    sleep "$HEAL_AFTER"
    l=$(leader "${NODES[@]}")
    log "new leader $l; API login there: $(api_login "$l" 1000003)"
    drv digest --node "$l" > "$BASE/$CID/after.dig"
    same_digest "$BASE/$CID/source.dig" "$BASE/$CID/after.dig" audit_log || { log "FAIL: data changed on the new leader"; return 1; }
    log "new leader: every table but the audit log (the drill writes there) equals the source"
    log "restart $old"
    # shellcheck disable=SC2086
    start "$old" ${args[$old]}
    writer_end
    verify || return 1

    m=$l
    back="$sd/back.db"
    log "back to a single server: backup of member $m's copy"
    quoted "$BIN" backup --db "$(ndir "$m")/store.db" "$back" || return 1
    quoted "$BIN" backup --check "$back" || return 1
    drv digest --node "$m" > "$BASE/$CID/member.dig"
    "$DRV" digest-db --db "$back" > "$BASE/$CID/back.dig"
    same_digest "$BASE/$CID/member.dig" "$BASE/$CID/back.dig" || { log "FAIL: backup differs from the member"; return 1; }
    stop_all
    ROLE[8]=single
    start_single 8 "$back" "$v2key"
    wait_ready 8 || { log "single server on the backup not ready"; return 1; }
    log "single server on the backup: ready, API login $(api_login 8 1000004), join link $(join_link "$BASE/$CID/s8/log")"
    stop_wait 8

    if [ -n "${PG_URL:-}" ]; then
        local schema="ofsd_seed_$$" url
        case "$PG_URL" in *\?*) url="$PG_URL&options=-csearch_path%3D$schema" ;; *) url="$PG_URL?options=-csearch_path%3D$schema" ;; esac
        "$DRV" pg-schema --db "$PG_URL" --schema "$schema" || { log "cannot create schema $schema"; return 1; }
        log "the backup to PostgreSQL (schema $schema) with openfsd migrate"
        quoted "$BIN" migrate --db "$url" "$back" || { "$DRV" pg-schema --db "$PG_URL" --schema "$schema" --drop 1; return 1; }
        "$DRV" digest-db --db "$url" > "$BASE/$CID/pg.dig"
        if same_digest "$BASE/$CID/back.dig" "$BASE/$CID/pg.dig"; then log "PostgreSQL holds the same rows"; else ok=1; fi
        log "seed a new group of one from PostgreSQL"
        mkdir -p "$BASE/$CID/pgseed"
        local pk
        pk=$("$BIN" cluster key --cluster-dir "$BASE/$CID/pgseed")
        if quoted "$BIN" cluster seed "$url" --cluster-id "$CID-pg" --node-id 1 --peers "1@$IP:$(cport 7)#$pk" \
            --cluster-dir "$BASE/$CID/pgseed"; then
            log "seeded from PostgreSQL"
        else
            ok=1
        fi
        "$DRV" pg-schema --db "$PG_URL" --schema "$schema" --drop 1
        [ $ok = 0 ] || return 1
    else
        log "PG_URL not set: PostgreSQL steps skipped"
    fi
    return 0
}

run() {
    local s=$1 fn=s_${1//-/_} ok
    log "=== $s"
    if ! declare -F "$fn" > /dev/null; then log "unknown scenario $s"; return 1; fi
    if "$fn"; then ok=PASS; else ok=FAIL; fi
    stop_all
    nft_clear
    record "$s" "$ok"
}

[ $# -gt 0 ] || { sed -n '2,40p' "$0"; exit 2; }
mkdir -p "$BASE"
[ -x "$DRV" ] || { echo "build the driver first: make build/cluster-driver"; exit 2; }
if [ "$1" = all ]; then
    set -- kill-leader kill-follower pause-leader partition-leader disk-loss spare witness readonly seed
fi
for s in "$@"; do run "$s"; done
