#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""Is a built client adapter fit to publish? And the zip it is published as.

  adapter-check.py dir DIR ID [--allow FILE] [--clients DIR]
      the files of one adapter, as its package.sh left them
  adapter-check.py pack DIR ZIP
      DIR as a zip the openfsd client unpacks itself (stored entries, sorted,
      fixed times: the same files give the same zip)
  adapter-check.py zip ZIP ID
      a downloaded package: its entries, then the same checks

An adapter ships its own program and libraries, Harmony, and licence texts.
Refused: anything else (FILE may allow more names, one per line), anything
named like one of the six clients' own files or equal to a file under the
--clients directory, debug symbols (separate, or still inside a program),
and the build computer's home directory anywhere in a file.
"""
import argparse
import os
import re
import struct
import sys
import tempfile
import zipfile

LAUNCHER = {"vpilot": "OpenfsdVpilot.exe"}  # the others: openfsd-ID.exe
CLIENTS = ("vpilot", "xpilot", "swift", "euroscope", "vatsys", "vrc")
OURS = re.compile(r"openfsd[a-z0-9._-]*\.(exe|dll|exe\.config|txt)", re.I)
TEXTS = re.compile(r"(licen[cs]e|copying|notice|readme)[a-z0-9._-]*", re.I)
OTHERS = {"0harmony.dll", "link.dll", "harmony.txt"}
SYMBOLS = (".pdb", ".dbg", ".debug", ".map", ".sym", ".lib", ".exp", ".obj", ".o", ".a", ".ilk", ".mdb", ".idb", ".i64")
MOST_BYTES = 64 << 20
MOST_FILES = 64


class Refused(Exception):
    pass


def symbols(path, data):
    """Why a program or library still carries debug symbols, or None."""
    if data[:2] != b"MZ" or len(data) < 0x40:
        raise Refused(f"{path}: not a Windows program or library")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise Refused(f"{path}: not a Windows program or library")
    nsec, _, symtab, nsym, optsize = struct.unpack_from("<HIIIH", data, pe + 6)
    if symtab or nsym:
        return "a symbol table (strip it)"
    opt = pe + 24
    secs = opt + optsize
    table = []
    for i in range(nsec):
        s = data[secs + 40 * i:secs + 40 * i + 40]
        name = s[:8].rstrip(b"\0")
        vsize, vaddr, rsize, roff = struct.unpack_from("<IIII", s, 8)
        table.append((vaddr, max(vsize, rsize), roff))
        if name.startswith((b".debug", b".stab", b"/")):
            return "debug sections (strip it)"
    if optsize < 96:
        return None
    magic = struct.unpack_from("<H", data, opt)[0]
    dirs = opt + (112 if magic == 0x20B else 96)
    if dirs + 8 * 7 > secs:
        return None
    rva, size = struct.unpack_from("<II", data, dirs + 8 * 6)  # the debug directory
    for vaddr, vsize, roff in table:
        if rva and vaddr <= rva < vaddr + vsize:
            at = roff + rva - vaddr
            for k in range(size // 28):
                kind = struct.unpack_from("<I", data, at + 28 * k + 12)[0]
                if kind == 17:
                    return "embedded debug symbols (DebugType=none)"
                if kind == 2:
                    return "a reference to a symbol file (DebugType=none)"
    return None


def client_files(root):
    """size -> paths, of every file under the clients' downloads."""
    by = {}
    for base, _, names in os.walk(root or os.devnull):
        for n in names:
            p = os.path.join(base, n)
            if os.path.isfile(p) and not os.path.islink(p):
                by.setdefault(os.path.getsize(p), []).append(p)
    return by


def check_dir(root, ident, allow=(), clients=None):
    if ident not in CLIENTS:
        raise Refused(f"{ident}: not one of {', '.join(CLIENTS)}")
    home = os.path.expanduser("~").encode()
    homes = [h for h in (home, home.decode().encode("utf-16-le")) if len(home) > 3]
    known = client_files(clients)
    total, count, bad = 0, 0, []
    for base, dirs, names in os.walk(root):
        dirs.sort()
        for d in dirs:
            if os.path.islink(os.path.join(base, d)):
                bad.append(f"{d}: a link")
        for n in sorted(names):
            p = os.path.join(base, n)
            rel = os.path.relpath(p, root).replace(os.sep, "/")
            low = n.lower()
            if os.path.islink(p) or not os.path.isfile(p):
                bad.append(f"{rel}: not a plain file")
                continue
            count += 1
            total += os.path.getsize(p)
            if low.endswith(SYMBOLS):
                bad.append(f"{rel}: debug symbols or a build product")
                continue
            if low.startswith(CLIENTS):
                bad.append(f"{rel}: named like a client's own file")
                continue
            if not (OURS.fullmatch(n) or TEXTS.fullmatch(n) or low in OTHERS or n in allow):
                bad.append(f"{rel}: not a file an adapter ships")
                continue
            with open(p, "rb") as f:
                data = f.read()
            for other in known.get(len(data), ()):
                with open(other, "rb") as f:
                    if f.read() == data:
                        bad.append(f"{rel}: the same file as one of a client's own")
                        break
            if low.endswith((".exe", ".dll")):
                try:
                    why = symbols(rel, data)
                except (Refused, struct.error) as e:
                    why = str(e) if isinstance(e, Refused) else "a damaged program"
                if why:
                    bad.append(f"{rel}: {why}")
            if any(h in data for h in homes):
                bad.append(f"{rel}: names this computer's home directory (build with paths mapped)")
    want = LAUNCHER.get(ident, f"openfsd-{ident}.exe")
    if not os.path.isfile(os.path.join(root, want)):
        bad.append(f"{want}: missing (the adapter's program, at the top level)")
    if total > MOST_BYTES or count > MOST_FILES:
        bad.append(f"{count} files, {total} bytes: too much for an adapter")
    if bad:
        raise Refused("\n".join(bad))
    return count, total


def pack(root, dst):
    with zipfile.ZipFile(dst, "w", compression=zipfile.ZIP_STORED) as z:
        for base, dirs, names in os.walk(root):
            dirs.sort()
            for n in sorted(names):
                p = os.path.join(base, n)
                info = zipfile.ZipInfo(os.path.relpath(p, root).replace(os.sep, "/"), (2026, 1, 1, 0, 0, 0))
                info.external_attr = 0o644 << 16
                with open(p, "rb") as f:
                    z.writestr(info, f.read())


def check_zip(path, ident):
    seen = set()
    with zipfile.ZipFile(path) as z, tempfile.TemporaryDirectory() as tmp:
        entries = z.infolist()
        if len(entries) > MOST_FILES or sum(e.file_size for e in entries) > MOST_BYTES:
            raise Refused("too much for an adapter")
        for e in entries:
            parts = e.filename.split("/")
            if (not re.fullmatch(r"[A-Za-z0-9._ -]+(/[A-Za-z0-9._ -]+)*", e.filename) or
                    any(p in (".", "..") or p.endswith((".", " ")) for p in parts) or len(e.filename) > 190):
                raise Refused(f"{e.filename!r}: not a name to unpack")
            if e.filename.lower() in seen:
                raise Refused(f"{e.filename}: twice")
            seen.add(e.filename.lower())
            if e.compress_type != zipfile.ZIP_STORED or e.flag_bits & 1:
                raise Refused(f"{e.filename}: compressed or encrypted (the client reads stored entries)")
            if (e.external_attr >> 16) & 0o170000 not in (0, 0o100000):
                raise Refused(f"{e.filename}: not a plain file")
            to = os.path.join(tmp, *parts)
            os.makedirs(os.path.dirname(to), exist_ok=True)
            with open(to, "wb") as f:
                f.write(z.read(e))
        return check_dir(tmp, ident, allow=[os.path.basename(e.filename) for e in entries
                                            if not e.filename.lower().endswith(SYMBOLS)])


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("dir")
    d.add_argument("dir")
    d.add_argument("id")
    d.add_argument("--allow")
    d.add_argument("--clients")
    k = sub.add_parser("pack")
    k.add_argument("dir")
    k.add_argument("zip")
    c = sub.add_parser("zip")
    c.add_argument("zip")
    c.add_argument("id")
    a = ap.parse_args()
    try:
        if a.cmd == "pack":
            pack(a.dir, a.zip)
            return 0
        if a.cmd == "dir":
            allow = []
            if a.allow and os.path.isfile(a.allow):
                with open(a.allow, encoding="utf-8") as f:
                    allow = [x.strip() for x in f if x.strip()]
            n, size = check_dir(a.dir, a.id, allow, a.clients)
        else:
            n, size = check_zip(a.zip, a.id)
    except (Refused, OSError, zipfile.BadZipFile) as e:
        for line in str(e).splitlines():
            print(f"adapter-check: {line}", file=sys.stderr)
        return 1
    print(f"adapter-check: {a.id}: {n} files, {size} bytes", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
