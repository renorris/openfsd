#!/usr/bin/env bash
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
    for n in "${NODES[@]}"; do sig CONT "$n"; sig KILL "$n"; done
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

run() {
    local s=$1 fn=s_${1//-/_} ok
    log "=== $s"
    if ! declare -F "$fn" > /dev/null; then log "unknown scenario $s"; return 1; fi
    if "$fn"; then ok=PASS; else ok=FAIL; fi
    stop_all
    nft_clear
    record "$s" "$ok"
}

[ $# -gt 0 ] || { sed -n '2,32p' "$0"; exit 2; }
mkdir -p "$BASE"
[ -x "$DRV" ] || { echo "build the driver first: make build/cluster-driver"; exit 2; }
if [ "$1" = all ]; then
    set -- kill-leader kill-follower pause-leader partition-leader disk-loss spare witness readonly
fi
for s in "$@"; do run "$s"; done
