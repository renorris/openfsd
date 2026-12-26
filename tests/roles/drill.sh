#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Multi-role drills with real processes on one Linux machine (docs/deployment.md,
# "Measured"). A 3-node core group, two edges and a relay run in network
# namespaces; build/roles-probe (three clients: a1, a2 on edge A, b1 on edge
# B) measures what users see and hear while a scenario breaks something: a1 and
# b1 talk all the time.
#
#   sudo is needed (namespaces, tc, nftables); the servers run as $USER.
#   tests/roles/drill.sh SCENARIO...      (or: all)
#
# Scenarios:
#   latency      30 s of texts and position changes: one-way latency same edge / across edges
#   relay        the edges reach each other through the relay (--relay-policy always);
#                kill -9 the relay half way: the edges go direct
#   kill-edge    kill -9 edge B: b1 resumes on edge A with its token (same session), and
#                gets its flight plan back from the core ("b1 flight plan relinked")
#   kill-leader  kill -9 the core leader: flying and chat go on; a login during the
#                election waits until the new leader answers, and gets the flight plans
#                the first probe filed before the kill (same account and labels)
#   drain        SIGTERM edge B, like an update: b1 moves to edge A and nobody notices
#   loss         5 % of what edge A sends to edge B gets lost for a while, then 20 %
#   partition    cut edge B off from every core for 15 s: its clients keep flying and
#                talking to edge A's; then heal
#
# Network (namespaces ofd-a, ofd-b, ofd-r, ofd-p; the cores in the root namespace):
#   probe <-> edge A: DELAY_A one way (default "20ms 10ms": 20-60 ms RTT)
#   probe <-> edge B: DELAY_B one way (default "75ms 5ms": ~150 ms RTT)
#   edge <-> edge, edge <-> core, relay: the machine itself (no delay)
#
# Environment: BIN (./openfsd), PROBE (build/roles-probe), BASE (/tmp/ofsd-roles),
#   DUR (30), DELAY_A, DELAY_B. Everything (processes, namespaces, qdiscs, nft
#   tables, the ip_forward setting) is restored on exit.
set -u
BIN=$(realpath "${BIN:-./openfsd}")
PROBE=$(realpath "${PROBE:-build/roles-probe}")
BASE=${BASE:-/tmp/ofsd-roles}
DUR=${DUR:-30}
DELAY_A=${DELAY_A:-20ms 10ms}
DELAY_B=${DELAY_B:-75ms 5ms}
RESULTS=${RESULTS:-$BASE.results.txt}
ME=$(id -un)
CORE_IP=10.77.1.1 # the root end of edge A's veth: local, so every namespace reaches it
CID=roles-drill
FORWARD_WAS=$(cat /proc/sys/net/ipv4/ip_forward)

declare -A NS=([a]=ofd-a [b]=ofd-b [r]=ofd-r [p]=ofd-p)
declare -A NET=([a]=1 [b]=2 [p]=3 [r]=4)
declare -A PIDF
CORE_LINK=()
ADMIN_PW=""

log() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*"; }
ip_of() { echo "10.77.${NET[$1]}.2"; }

net_up() {
    local k ns n
    sudo sysctl -qw net.ipv4.ip_forward=1
    for k in a b r p; do
        ns=${NS[$k]}
        n=${NET[$k]}
        sudo ip netns add "$ns"
        sudo ip link add "v$ns" type veth peer name eth0 netns "$ns"
        sudo ip addr add "10.77.$n.1/24" dev "v$ns"
        sudo ip link set "v$ns" up
        sudo ip netns exec "$ns" ip addr add "10.77.$n.2/24" dev eth0
        sudo ip netns exec "$ns" ip link set eth0 up
        sudo ip netns exec "$ns" ip link set lo up
        sudo ip netns exec "$ns" ip route add default via "10.77.$n.1"
    done
    # client RTT: on both ends of the probe's veth, by edge address
    local a b
    a=$(ip_of a)
    b=$(ip_of b)
    shape() { # dev, match (src|dst), [netns]
        local x=(sudo)
        [ -n "${3:-}" ] && x+=(ip netns exec "$3")
        "${x[@]}" tc qdisc add dev "$1" root handle 1: prio bands 4 priomap 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
        "${x[@]}" tc qdisc add dev "$1" parent 1:2 handle 20: netem delay $DELAY_A
        "${x[@]}" tc qdisc add dev "$1" parent 1:3 handle 30: netem delay $DELAY_B
        "${x[@]}" tc filter add dev "$1" parent 1: protocol ip prio 1 u32 match ip "$2" "$a/32" flowid 1:2
        "${x[@]}" tc filter add dev "$1" parent 1: protocol ip prio 1 u32 match ip "$2" "$b/32" flowid 1:3
    }
    shape eth0 dst "${NS[p]}"
    shape "v${NS[p]}" src
}

net_down() {
    local k
    for k in a b r p; do
        sudo ip netns del "${NS[$k]}" 2> /dev/null
        sudo ip link del "v${NS[$k]}" 2> /dev/null
    done
    sudo sysctl -qw net.ipv4.ip_forward="$FORWARD_WAS"
}

# run NAME NETNS(or "") ARGS...: start openfsd as $ME, pid in $BASE/NAME.pid
run() {
    local name=$1 ns=$2
    shift 2
    local pre=()
    [ -n "$ns" ] && pre=(sudo ip netns exec "$ns" runuser -u "$ME" --)
    "${pre[@]}" bash -c 'echo $$ > "$1"; shift; exec "$@"' _ "$BASE/$name.pid" "$BIN" "$@" \
        >> "$BASE/$name.log" 2>&1 < /dev/null &
    disown $! 2> /dev/null
    sleep 0.3
    PIDF[$name]=$BASE/$name.pid
}

kill9() { local f=${PIDF[$1]:-}; [ -n "$f" ] && [ -f "$f" ] && kill -9 "$(cat "$f")" 2> /dev/null; rm -f "$f"; }
stop_all() { local n; for n in "${!PIDF[@]}"; do kill9 "$n"; done; }
cleanup() { stop_all; sleep 0.3; net_down; }
trap cleanup EXIT

core_peers=""
cores_setup() {
    local n k
    core_peers=""
    for n in 1 2 3; do
        mkdir -p "$BASE/c$n" && chmod 700 "$BASE/c$n"
        k=$("$BIN" cluster key --cluster-dir "$BASE/c$n") || { log "no cluster key"; exit 1; }
        core_peers+="${core_peers:+,}$n@$CORE_IP:$((27100 + n))#$k/voter"
    done
}

core_start() { # n [extra]
    local n=$1
    shift
    run "c$n" "" --role core --cluster-id "$CID" --node-id "$n" --peers "$core_peers" \
        --cluster-dir "$BASE/c$n" --v2-listen "$CORE_IP:$((27200 + n))" --v2-key "$BASE/c$n/v2.key" \
        --http "$CORE_IP:$((28100 + n))" --edge-keys any --edge-id "$((100 + n))" "$@"
}

readyz() { curl -s --max-time 2 "http://$CORE_IP:$((28100 + $1))/readyz"; }

leader() {
    local n l
    for n in 1 2 3; do
        l=$(readyz "$n" | jq -r '.cluster.leader // empty' 2> /dev/null)
        if [ -n "$l" ] && [ "$l" != 0 ]; then echo "$l"; return; fi
    done
    echo 0
}

has_leader() { [ "$(leader)" != 0 ]; }
new_leader() { local x; x=$(leader); [ "$x" != 0 ] && [ "$x" != "$1" ]; } # not $1

wait_for() { # seconds command...: until it succeeds
    local t=$1 i
    shift
    for i in $(seq 1 $((t * 5))); do "$@" > /dev/null 2>&1 && return 0; sleep 0.2; done
    return 1
}

join_link() { grep -o 'openfsd://[^ ]*' "$BASE/$1.log" | tail -1; }

edge_start() { # a|b [extra]
    local k=$1 id
    shift
    id=$([ "$k" = a ] && echo 11 || echo 12)
    local cores=()
    local l
    for l in "${CORE_LINK[@]}"; do cores+=(--core "$l"); done
    run "e$k" "${NS[$k]}" --role edge "${cores[@]}" --edge-id "$id" --region eu \
        --v2-listen "$(ip_of "$k"):6810" --v2-key "$BASE/e$k.key" --db "$BASE/e$k.db" \
        --http "$(ip_of "$k"):8080" --metrics-token drill "$@"
}

relay_start() {
    local cores=() l
    for l in "${CORE_LINK[@]}"; do cores+=(--core "$l"); done
    run relay "${NS[r]}" --role relay "${cores[@]}" --edge-id 31 --region eu \
        --v2-listen "$(ip_of r):6810" --v2-key "$BASE/relay.key" --db "$BASE/relay.db" --http "$(ip_of r):8080"
}

edge_ready() { sudo ip netns exec "${NS[$1]}" curl -s --max-time 2 "http://$(ip_of "$1"):8080/readyz" | jq -e '.roles.registered == true and .roles.peers_up >= 1' > /dev/null; }

bring_up() { # [edge flags...]
    rm -rf "${BASE:?}"/*
    mkdir -p "$BASE"
    cores_setup
    local n
    for n in 1 2 3; do core_start "$n" --cluster-bootstrap; done
    wait_for 30 has_leader || { log "no core leader"; return 1; }
    for n in 1 2 3; do CORE_LINK[$((n - 1))]=$(join_link "c$n"); done
    ADMIN_PW=$(grep -ho 'created administrator: CID 1, password [^ ]*' "$BASE"/c*.log | head -1 | awk '{print $NF}')
    [ -n "$ADMIN_PW" ] || { log "no administrator password in the core logs"; return 1; }
    edge_start a "$@"
    edge_start b "$@"
    wait_for 20 edge_ready a && wait_for 20 edge_ready b || { log "edges not ready"; return 1; }
    log "up: leader core $(leader), edges $(join_link ea) $(join_link eb)"
}

probe() { # seconds out
    sudo ip netns exec "${NS[p]}" runuser -u "$ME" -- timeout $(($1 + 20)) "$PROBE" --a "$(join_link ea)" \
        --b "$(join_link eb)" --cid 1 --secret "$ADMIN_PW" --seconds "$1" --file-plans --voice > "$2" 2>&1
}

summary() { # scenario out
    {
        echo "== $1"
        grep -E '^(path|text|position|voice)' "$2" | sed 's/^/  /'
        grep -E '^t=' "$2" | grep -vE '^t=[0-9.]+ [ab][12] online \(session' | sed 's/^/  /'
    } | tee -a "$RESULTS"
}

s_latency() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out"
    summary latency "$BASE/probe.out"
    if grep -E '^voice' "$BASE/probe.out" | grep -q ' 0 over'; then
        log "FAILED: the end of no transmission came through"
        echo "  FAILED: the end of no transmission came through" >> "$RESULTS"
        return 1
    fi
}

s_relay() {
    bring_up --relay-policy always || return 1
    relay_start
    sleep 5
    probe "$DUR" "$BASE/probe.out" &
    local p=$!
    sleep $((DUR / 2))
    log "kill -9 the relay"
    kill9 relay
    wait "$p"
    summary "relay (killed at $((DUR / 2)) s)" "$BASE/probe.out"
}

s_kill_edge() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out" &
    local p=$!
    sleep 10
    log "kill -9 edge B"
    kill9 eb
    wait "$p"
    summary "kill-edge (edge B killed at 10 s)" "$BASE/probe.out"
}

s_drain() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out" &
    local p=$!
    sleep 10
    log "SIGTERM to edge B"
    kill -TERM "$(cat "${PIDF[eb]}")"
    wait "$p"
    summary "drain (SIGTERM to edge B at 10 s)" "$BASE/probe.out"
}

voice_total() { # a|b series: a counter of an edge
    sudo ip netns exec "${NS[$1]}" curl -s --max-time 2 -H 'Authorization: Bearer drill' \
        "http://$(ip_of "$1"):8080/metrics" | awk -v s="$2" '$1 == s { print $2 }'
}

s_loss() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out" &
    local p=$! dev=eth0 ns=${NS[a]} pc
    sleep $((DUR / 5))
    for pc in 5 20; do
        log "$pc % loss from edge A to edge B"
        sudo ip netns exec "$ns" tc qdisc add dev $dev root handle 1: prio bands 4 priomap 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
        sudo ip netns exec "$ns" tc qdisc add dev $dev parent 1:4 handle 40: netem loss "$pc%"
        sudo ip netns exec "$ns" tc filter add dev $dev parent 1: protocol ip prio 1 u32 match ip dst "$(ip_of b)/32" flowid 1:4
        sleep $((DUR / 5))
        log "edges that get every frame twice: $(voice_total a openfsd_edge_voice_lossy_peers)"
        sudo ip netns exec "$ns" tc qdisc del dev $dev root
        sleep $((DUR / 10))
    done
    wait "$p"
    summary "loss (edge A to edge B, 5 % and 20 % for $((DUR / 5)) s each)" "$BASE/probe.out"
}

s_kill_leader() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out" &
    local p=$! l t0 t1
    sleep 10
    l=$(leader)
    log "kill -9 core leader $l"
    kill9 "c$l"
    t0=$(date +%s%N)
    # a new login meanwhile: through edge A, alone
    sudo ip netns exec "${NS[p]}" runuser -u "$ME" -- timeout 30 "$PROBE" --a "$(join_link ea)" --b "$(join_link ea)" \
        --cid 1 --secret "$ADMIN_PW" --seconds 12 > "$BASE/login.out" 2>&1 &
    local lp=$!
    wait_for 20 new_leader "$l"
    t1=$(date +%s%N)
    wait "$lp"
    wait "$p"
    summary "kill-leader (core $l killed at 10 s; core $(leader) leads after $(((t1 - t0) / 1000000)) ms)" "$BASE/probe.out"
    echo "  login started during the election: $(grep -m1 ' a1 online' "$BASE/login.out")" | tee -a "$RESULTS"
    echo "  its flight plans: $(grep -c 'flight plan relinked' "$BASE/login.out") of 3 relinked" | tee -a "$RESULTS"
    grep 'flight plan relinked' "$BASE/login.out" | sed 's/^/    /' | tee -a "$RESULTS"
    core_start "$l"
}

s_partition() {
    bring_up || return 1
    probe "$DUR" "$BASE/probe.out" &
    local p=$! ns=${NS[b]}
    sleep 8
    log "cut edge B off from the cores for 15 s"
    sudo ip netns exec "$ns" nft add table inet ofd_drill
    sudo ip netns exec "$ns" nft 'add chain inet ofd_drill out { type filter hook output priority 0; }'
    sudo ip netns exec "$ns" nft 'add chain inet ofd_drill in { type filter hook input priority 0; }'
    sudo ip netns exec "$ns" nft add rule inet ofd_drill out ip daddr "$CORE_IP" udp dport 27201-27203 drop
    sudo ip netns exec "$ns" nft add rule inet ofd_drill in ip saddr "$CORE_IP" udp sport 27201-27203 drop
    sleep 15
    sudo ip netns exec "$ns" nft delete table inet ofd_drill
    log "healed"
    wait "$p"
    summary "partition (edge B cut off from the cores 8-23 s)" "$BASE/probe.out"
}

run_one() {
    case $1 in
    latency) s_latency ;;
    relay) s_relay ;;
    kill-edge) s_kill_edge ;;
    drain) s_drain ;;
    loss) s_loss ;;
    kill-leader) s_kill_leader ;;
    partition) s_partition ;;
    *) echo "unknown scenario $1" >&2; return 1 ;;
    esac
    stop_all
    sleep 1
}

[ $# -gt 0 ] || { sed -n '5,37p' "$0"; exit 2; }
[ "$1" = all ] && set -- latency relay kill-edge drain loss kill-leader partition
mkdir -p "$BASE"
: > "$RESULTS.tmp" && mv "$RESULTS.tmp" "$RESULTS"
net_up
for s in "$@"; do
    log "scenario $s"
    run_one "$s"
done
log "results in $RESULTS"
