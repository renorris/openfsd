#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Peer-to-peer NAT matrix (docs/p2p.md): two pilots behind emulated NATs,
# each kind against each kind, with a v2 server on the "internet" between
# them. Linux only, as root (network namespaces and nftables); everything
# lives in namespaces named p2p-*, which are removed afterwards.
#
#   sudo [DELAY_MS=25] tests/bench/p2p_nat.sh [build/p2p_nat] [kinds...]
#
# KINDS_A="..." gives A other kinds than B, BIN_B=... gives B another build (an
# older client, say), NO_STUN=1 leaves the STUN servers silent.
#
# Kinds: cone (full cone: endpoint-independent mapping and filtering),
# addr (address-restricted cone), port (port-restricted cone: plain
# masquerade), sym (symmetric: a new random port per destination), block
# (symmetric, with the 512 ports that a carrier gives one customer), router
# (sym, and miniupnpd to ask for a port: PCP, NAT-PMP and UPnP).
#
# The names of all public STUN servers the client knows lead to stand-ins on
# the "internet": each client has a hosts file of its own, mounted over
# /etc/hosts for it alone. Nothing leaves the namespaces.
#
# The "internet" is 11.0.0.0/24, as miniupnpd does not serve a documentation
# address. It exists in the namespaces only.
#
# Like a home router, each NAT drops unsolicited datagrams to itself in its
# input chain: otherwise Linux conntrack would remember a peer's first
# packet (refused by the NAT itself) and give the host's own packets to that
# peer a new port, which no real port-restricted router does.
#
# Topology: p2p-srv 11.0.0.1 -- bridge in p2p-core -- p2p-natA 11.0.0.11 /
# 192.168.1.1 -- p2p-hA 192.168.1.2, and the same for B with .12 and 192.168.2.0/24.
set -eu

BIN=${1:-build/p2p_nat}
[ $# -gt 0 ] && shift
KINDS=${*:-cone addr port sym}
KINDS_A=${KINDS_A:-$KINDS}
BIN=$(readlink -f "$BIN")
BIN_B=$(readlink -f "${BIN_B:-$BIN}")
HERE=$(cd "$(dirname "$0")" && pwd)
STUN="11.0.0.101 11.0.0.102 11.0.0.103 11.0.0.104 11.0.0.105 11.0.0.106 11.0.0.107 11.0.0.108"
NS="p2p-core p2p-srv p2p-natA p2p-natB p2p-hA p2p-hB"
OUT=$(mktemp -d)

# A hosts file with every STUN server's name, spread over eight addresses.
{
    echo "127.0.0.1 localhost"
    sed -n 's/^ *"\(.*\):[0-9]*",$/\1/p' "$HERE/../../src/client/stun_servers.c" | sort -u |
        awk '{ print "11.0.0.10" (NR % 8 + 1), $1 }'
} >"$OUT/hosts"

host() { # host NS COMMAND...: run it there, with that hosts file
    ns=$1
    shift
    ip netns exec "$ns" unshare -m sh -c 'mount --bind "$1" /etc/hosts; shift; exec "$@"' sh "$OUT/hosts" "$@"
}

teardown() {
    for n in $NS; do ip netns pids "$n" 2>/dev/null | xargs -r kill 2>/dev/null || true; done
    sleep 0.2
    for n in $NS; do ip netns del "$n" 2>/dev/null || true; done
}

link() { # link NS1 IF1 NS2 IF2
    ip link add "$2" netns "$1" type veth peer name "$4" netns "$3"
    ip -n "$1" link set "$2" up
    ip -n "$3" link set "$4" up
}

setup() {
    for n in $NS; do ip netns add "$n"; ip -n "$n" link set lo up; done
    ip -n p2p-core link add br0 type bridge
    ip -n p2p-core link set br0 up
    link p2p-srv srv0 p2p-core csrv
    link p2p-natA wan p2p-core cna
    link p2p-natB wan p2p-core cnb
    for i in csrv cna cnb; do
        ip -n p2p-core link set "$i" master br0
        # one-way delay towards each party (DELAY_MS, default 0): the time to establish then shows
        [ "${DELAY_MS:-0}" -gt 0 ] && ip netns exec p2p-core tc qdisc add dev "$i" root netem delay "${DELAY_MS}ms"
    done
    ip -n p2p-srv addr add 11.0.0.1/24 dev srv0
    ip -n p2p-natA addr add 11.0.0.11/24 dev wan
    ip -n p2p-natB addr add 11.0.0.12/24 dev wan
    link p2p-natA lan p2p-hA eth0
    link p2p-natB lan p2p-hB eth0
    ip -n p2p-natA addr add 192.168.1.1/24 dev lan
    ip -n p2p-natB addr add 192.168.2.1/24 dev lan
    ip -n p2p-hA addr add 192.168.1.2/24 dev eth0
    ip -n p2p-hB addr add 192.168.2.2/24 dev eth0
    ip -n p2p-hA route add default via 192.168.1.1
    ip -n p2p-hB route add default via 192.168.2.1
    ip netns exec p2p-natA sysctl -qw net.ipv4.ip_forward=1
    ip netns exec p2p-natB sysctl -qw net.ipv4.ip_forward=1
    for i in $STUN; do ip -n p2p-srv addr add "$i/24" dev srv0; done
}

nat() { # nat NS KIND HOST PUBLIC
    case "$2" in
    cone)
        ip netns exec "$1" nft -f - <<EOF
table ip p2p {
    chain p2p_pre { type nat hook prerouting priority -100; iifname "wan" udp dport 1024-65535 dnat to $3; }
    chain p2p_post { type nat hook postrouting priority 100; oifname "wan" masquerade; }
}
EOF
        ;;
    addr)
        ip netns exec "$1" nft -f - <<EOF
table ip p2p {
    set contacted {
        type ipv4_addr
        flags dynamic,timeout
        timeout 2m
    }
    chain p2p_in {
        type filter hook input priority 0; policy accept;
        iifname "wan" udp dport 1024-65535 drop
    }
    chain p2p_fwd {
        type filter hook forward priority 0; policy accept;
        iifname "lan" oifname "wan" update @contacted { ip daddr }
    }
    chain p2p_pre {
        type nat hook prerouting priority -100; policy accept;
        iifname "wan" ip saddr @contacted udp dport 1024-65535 dnat to $3
    }
    chain p2p_post {
        type nat hook postrouting priority 100; policy accept;
        oifname "wan" masquerade
    }
}
EOF
        ;;
    port)
        ip netns exec "$1" nft -f - <<EOF
table ip p2p {
    chain p2p_in { type filter hook input priority 0; policy accept; iifname "wan" udp dport 1024-65535 drop; }
    chain p2p_post { type nat hook postrouting priority 100; oifname "wan" masquerade; }
}
EOF
        ;;
    block)
        ip netns exec "$1" nft -f - <<EOF
table ip p2p {
    chain p2p_in { type filter hook input priority 0; policy accept; iifname "wan" udp dport 1024-65535 drop; }
    chain p2p_post { type nat hook postrouting priority 100; oifname "wan" meta l4proto udp masquerade to :40448-40959 random; }
}
EOF
        ;;
    router)
        # miniupnpd puts its rules into the chains with its name.
        ip netns exec "$1" nft -f - <<EOF
table inet filter {
    chain miniupnpd { }
    chain prerouting_miniupnpd { }
    chain postrouting_miniupnpd { }
    chain forward { type filter hook forward priority 0; policy accept; jump miniupnpd; }
    chain input { type filter hook input priority 0; policy accept; iifname "wan" udp dport 1024-65535 drop; }
    chain prerouting { type nat hook prerouting priority -100; policy accept; jump prerouting_miniupnpd; }
    chain postrouting { type nat hook postrouting priority 100; policy accept; jump postrouting_miniupnpd; oifname "wan" masquerade random; }
}
EOF
        cat >"$OUT/$1.conf" <<EOF
ext_ifname=wan
ext_ip=$4
listening_ip=lan
port=5000
enable_pcp_pmp=${PCP:-yes}
enable_upnp=${UPNP:-yes}
upnp_table_name=filter
upnp_nat_table_name=filter
upnp_forward_chain=miniupnpd
upnp_nat_chain=prerouting_miniupnpd
upnp_nat_postrouting_chain=postrouting_miniupnpd
uuid=00000000-0000-0000-0000-000000000001
allow 1024-65535 0.0.0.0/0 1024-65535
EOF
        ip netns exec "$1" miniupnpd -d -f "$OUT/$1.conf" -P "$OUT/$1.pid" >"$OUT/$1.log" 2>&1 &
        ;;
    sym)
        ip netns exec "$1" nft -f - <<EOF
table ip p2p {
    chain p2p_in { type filter hook input priority 0; policy accept; iifname "wan" udp dport 1024-65535 drop; }
    chain p2p_post { type nat hook postrouting priority 100; oifname "wan" masquerade random; }
}
EOF
        ;;
    esac
}

trap teardown EXIT INT TERM
teardown
printf '%-6s %-6s %-8s %-8s %-10s %-10s %s\n' A B "A path" "B path" "A ms" "B ms" "A via"
for ka in $KINDS_A; do
    for kb in $KINDS; do
        setup
        nat p2p-natA "$ka" 192.168.1.2 11.0.0.11
        nat p2p-natB "$kb" 192.168.2.2 11.0.0.12
        [ -n "${NO_STUN:-}" ] || ip netns exec p2p-srv "$BIN" stun $STUN >"$OUT/stun" 2>&1 &
        : >"$OUT/srv" # or the last pair's link is still there
        ip netns exec p2p-srv "$BIN" serve --listen 11.0.0.1:6810 >"$OUT/srv" 2>&1 &
        i=0
        while ! grep -q 'join link' "$OUT/srv" && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
        L=$(grep -o 'openfsd://[^ ]*' "$OUT/srv")
        host p2p-hA "$BIN" peer "$L" --cid 1 --lat 53.42 --wait 25 --hold 3 >"$OUT/a" 2>&1 &
        pa=$!
        host p2p-hB "$BIN_B" peer "$L" --cid 2 --lat 53.424 --wait 25 --hold 3 >"$OUT/b" 2>&1 &
        pb=$!
        wait $pa || true
        wait $pb || true
        ra=$(grep '^result' "$OUT/a" || echo "result path=none path_ms=-1 addr=-")
        rb=$(grep '^result' "$OUT/b" || echo "result path=none path_ms=-1 addr=-")
        get() { echo "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }
        printf '%-6s %-6s %-8s %-8s %-10s %-10s %s\n' "$ka" "$kb" "$(get "$ra" path)" "$(get "$rb" path)" \
            "$(get "$ra" path_ms)" "$(get "$rb" path_ms)" "$(get "$ra" addr)"
        for x in A:$ka B:$kb; do # both clients have ended: their routers forward nothing any more
            [ "${x#*:}" = router ] || continue
            left=$(ip netns exec "p2p-nat${x%%:*}" nft list chain inet filter prerouting_miniupnpd | grep -c dnat || true)
            [ "$left" = 0 ] || echo "  ${x%%:*}'s router still forwards $left port(s)"
        done
        teardown
    done
done
rm -rf "$OUT"
