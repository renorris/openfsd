#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""The public STUN servers a client asks for its public address (docs/p2p.md).

    tools/stun-servers.py LIST...            ask every server in the lists, write src/client/stun_servers.c
    tools/stun-servers.py --recheck          ask those in src/client/stun_servers.c again, and say who is gone
    tools/stun-servers.py --recheck --write  the same, and drop them

LIST is a file with one host:port a line, such as candidates.txt of
https://github.com/pradt2/always-online-stun (MIT licence). Run it by hand before a
release, from a network with IPv4. Each server gets three requests of 20
bytes, as a client sends them. Kept are names (no bare addresses: those move)
that answered at least twice, from the address asked, with the same public IP
as most others saw.
"""
import collections
import concurrent.futures
import os
import re
import select
import socket
import struct
import sys
import time

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "client", "stun_servers.c")
COOKIE = 0x2112A442
ROUNDS = 3
HOST = re.compile(r"^(?=.{4,63}$)([a-z0-9]([a-z0-9-]*[a-z0-9])?\.)+[a-z][a-z0-9-]*[a-z0-9]$")
# Large operators, asked whatever the lists say.
KNOWN = ["stun.l.google.com:19302", "stun1.l.google.com:19302", "stun2.l.google.com:19302",
         "stun3.l.google.com:19302", "stun4.l.google.com:19302", "stun.cloudflare.com:3478"]


def entry(line):
    host, sep, port = line.strip().lower().rpartition(":")
    if not sep or not port.isdigit() or not 1 <= int(port) <= 65535 or not HOST.match(host):
        return None
    return host, int(port)


def resolve(e):
    try:
        return socket.getaddrinfo(e[0], e[1], socket.AF_INET, socket.SOCK_DGRAM)[0][4]
    except OSError:
        return None


def mapped(p, txid):
    """The address in a Binding success response, or None."""
    if len(p) < 20 or p[:2] != b"\x01\x01" or p[8:20] != txid or struct.unpack(">I", p[4:8])[0] != COOKIE:
        return None
    off, end, plain = 20, 20 + struct.unpack(">H", p[2:4])[0], None
    if end != len(p):
        return None
    while off + 4 <= end:
        kind, n = struct.unpack(">HH", p[off:off + 4])
        v = p[off + 4:off + 4 + n]
        if kind == 0x0020 and n == 8 and len(v) == 8 and v[1] == 1:
            ip = struct.unpack(">I", v[4:])[0] ^ COOKIE
            return socket.inet_ntoa(struct.pack(">I", ip)), struct.unpack(">H", v[2:4])[0] ^ (COOKIE >> 16)
        if kind == 0x0001 and n == 8 and len(v) == 8 and v[1] == 1:  # all that servers of RFC 3489 send
            plain = socket.inet_ntoa(v[4:]), struct.unpack(">H", v[2:4])[0]
        off += 4 + (n + 3 & ~3)
    return plain


def ask(servers):
    """{entry: [mapped address, ...]} after ROUNDS requests to each."""
    with concurrent.futures.ThreadPoolExecutor(48) as pool:
        addrs = {e: a for e, a in zip(servers, pool.map(resolve, servers)) if a}
    print(f"{len(servers)} names, {len(addrs)} with an IPv4 address", file=sys.stderr)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setblocking(False)
    got, sent = collections.defaultdict(list), {}

    def read(until):
        while (left := until - time.monotonic()) > 0:
            if not select.select([s], [], [], left)[0]:
                return
            try:
                p, src = s.recvfrom(2048)
            except OSError:
                continue  # an ICMP error of an earlier request
            e = sent.get(p[8:20])
            if e and addrs[e] == src and (m := mapped(p, p[8:20])):
                got[e].append(m)
                del sent[p[8:20]]

    for _ in range(ROUNDS):
        for e, a in addrs.items():
            txid = os.urandom(12)
            sent[txid] = e
            try:
                s.sendto(struct.pack(">HHI", 1, 0, COOKIE) + txid, a)
            except OSError:
                pass
            read(time.monotonic() + 0.004)
        read(time.monotonic() + 2.5)
    return got


def current():
    with open(OUT, encoding="ascii") as f:
        return [e for e in map(entry, re.findall(r'"([^"]+)"', f.read())) if e]


def write(good):
    with open(OUT, "w", encoding="ascii") as f:
        f.write("/* SPDX-FileCopyrightText: 2026 Reese Norris */\n/* SPDX-License-Identifier: MIT */\n\n"
                "/* Public STUN servers, written by tools/stun-servers.py: do not edit. They\n"
                " * belong to many operators, none of them connected with openfsd. */\n"
                '#include "client/stun.h"\n\nconst char *const stun_servers[] = {\n')
        f.writelines(f'    "{h}:{p}",\n' for h, p in good)
        f.write("};\nconst size_t stun_nservers = sizeof stun_servers / sizeof stun_servers[0];\n")


def main(argv):
    recheck = "--recheck" in argv
    files = [a for a in argv if not a.startswith("--")]
    if recheck == bool(files):
        sys.exit(__doc__)
    lines = []
    for name in files:
        with open(name, encoding="ascii", errors="replace") as f:
            lines += f.read().splitlines()
    servers = current() if recheck else sorted({e for e in map(entry, lines + KNOWN) if e})
    got = ask(servers)
    ips = collections.Counter(ip for v in got.values() for ip, _ in v)
    if not ips:
        sys.exit("no answers at all: is there IPv4 here, and may UDP leave?")
    me = ips.most_common(1)[0][0]
    good = [e for e in servers if len([1 for ip, _ in got[e] if ip == me]) >= 2 and all(ip == me for ip, _ in got[e])]
    print(f"{len(good)} of {len(servers)} are good; {len({p for v in got.values() for _, p in v})} public port(s) seen",
          file=sys.stderr)
    if recheck:
        for h, p in sorted(set(servers) - set(good)):
            print(f"gone: {h}:{p}")
    if not recheck or "--write" in argv:
        if len(good) < 50:
            sys.exit("too few to be believed: nothing written")
        write(good)


if __name__ == "__main__":
    main(sys.argv[1:])
