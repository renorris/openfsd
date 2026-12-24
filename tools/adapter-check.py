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

An adapter ships its own program and libraries, and licence texts: openfsd's,
and that of each of Harmony, MinHook and Monocypher (the adapter library has
it inside) that is in one of its files.
Refused: anything else (FILE may allow more names, one per line), anything
named like one of the six clients' own files or equal to a file under the
--clients directory, debug symbols (separate, or still inside a program),
a path below anyone's home directory or the name of the private directory
($OPENFSD_ADAPTERS_PRIVATE) anywhere in a file, and what only a test build has
(adapters/native/build.sh --stub and --test-faults).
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
OTHERS = {"link.dll", "harmony.txt", "monocypher.txt"}
# whose text: its names in native and in .NET packages, words of it, and what in a program shows that it is inside
LICENCES = {
    "openfsd": (("license.txt", "licenses/openfsd.txt"), b"Reese Norris", None),
    "Harmony": (("license-harmony.txt", "licenses/harmony.txt"), b"Andreas Pardeike", b"HarmonyLib"),
    "MinHook": (("license-minhook.txt", "licenses/minhook.txt"), b"Tsuda Kageyu", b"MH_ERROR_ALREADY_INITIALIZED"),
    "Monocypher": (("license-monocypher.txt", "licenses/monocypher.txt"), b"Loup Vaillant", b"openfsd-adapter "),
}
CARRIERS = {"openfsd.harmony.dll": "Harmony", "openfsd_adapter.dll": "Monocypher"}
SYMBOLS = (".pdb", ".dbg", ".debug", ".map", ".sym", ".lib", ".exp", ".obj", ".o", ".a", ".ilk", ".mdb", ".idb", ".i64")
HOMES = (r"/Users/[\w.-]", r"/home/[\w.-]", r"[A-Za-z]:[\\/]+[Uu]sers[\\/]+[\w.-]")
TEST_BUILD = "never publish this file"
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


def wide(text):
    return text.encode("utf-16-le")


def leaks():
    """(pattern, what it shows) for text that must not be in a file, as ASCII and as UTF-16."""
    out = []
    for h in HOMES:
        out.append((re.compile(h.encode(), re.A), "a path in a home directory (build with paths mapped)"))
        # the same with a zero byte after each character: sets are one character, the rest stands for itself
        w = re.sub(r"(\[[^]]*\]\+?|\\?.)", lambda m: "(?:" + m[1].rstrip("+") + r"\x00)" + ("+" if m[1].endswith("+") else ""), h)
        out.append((re.compile(w.encode(), re.A), "a path in a home directory (build with paths mapped)"))
    names = [(TEST_BUILD, "a test build")]
    home = os.path.expanduser("~")
    if len(home) > 3:
        names.append((home, "this computer's home directory (build with paths mapped)"))
    private = os.path.basename(os.path.normpath(os.environ.get("OPENFSD_ADAPTERS_PRIVATE") or ""))
    if len(private) > 3:
        names.append((private, "the name of the private directory (build with paths mapped)"))
    for text, what in names:
        for form in (text.encode(), wide(text)):
            out.append((re.compile(re.escape(form), re.I), what))
    return out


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
    forbidden = leaks()
    known = client_files(clients)
    total, count, bad = 0, 0, []
    inside, texts = {"openfsd": None}, set()  # whose code, and the first file it is in; whose text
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
            for who, (called, words, _) in LICENCES.items():
                if rel.lower() in called and words in data:
                    texts.add(who)
            if low.endswith((".exe", ".dll")):
                for who, (_, _, mark) in LICENCES.items():
                    if CARRIERS.get(low) == who or (mark and mark in data):
                        inside.setdefault(who, rel)
                try:
                    why = symbols(rel, data)
                except (Refused, struct.error) as e:
                    why = str(e) if isinstance(e, Refused) else "a damaged program"
                if why:
                    bad.append(f"{rel}: {why}")
            for what in sorted({what for pattern, what in forbidden if pattern.search(data)}):
                bad.append(f"{rel}: {what}")
    want = LAUNCHER.get(ident, f"openfsd-{ident}.exe")
    if not os.path.isfile(os.path.join(root, want)):
        bad.append(f"{want}: missing (the adapter's program, at the top level)")
    for who, where in inside.items():
        if who not in texts:
            bad.append(f"the licence text of {who} is missing" + (f": it is in {where}" if where else ""))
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
