#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""Is a built client adapter fit to publish? And the zip it is published as.

  adapter-check.py dir DIR ID [--platform windows-x86_64|macos] [--allow FILE] [--clients DIR]
      the files of one adapter, as its package.sh left them
  adapter-check.py pack DIR ZIP
      DIR as a zip the openfsd client unpacks itself (stored entries, sorted,
      fixed times: the same files give the same zip)

An adapter ships its own program and libraries, and licence texts: openfsd's,
and that of each of Harmony, MinHook, Monocypher, Opus and miniaudio (the
adapter library has the last three inside) that is in one of its files.
Refused: anything else (FILE may allow more names, one per line), anything
named like one of the six clients' own files or equal to a file under the
--clients directory, debug symbols (separate, or still inside a program),
a path below anyone's home directory anywhere in a file, and what only a test build has
(adapters/native/build.sh --stub and --test-faults, adapters/managed/build.sh --test-module, adapters/coreclr/build.sh
--driver). On macOS a program or library has to be for both processors, signed, and to need nothing but the system.
"""
import argparse
import os
import re
import struct
import sys
import zipfile

LAUNCHER = {"vpilot": "OpenfsdVpilot.exe"}  # the others: openfsd-ID.exe
CLIENTS = ("vpilot", "xpilot", "swift", "euroscope", "vatsys", "vrc")
OURS = {
    "windows-x86_64": re.compile(r"openfsd[a-z0-9._-]*\.(exe|dll|exe\.config|txt)", re.I),
    "macos": re.compile(r"openfsd-[a-z]+|libopenfsd_[a-z]+\.dylib|Openfsd\.Adapter\.[a-z]+\.dll|openfsd\.txt"),
}
TEXTS = re.compile(r"(licen[cs]e|copying|notice|readme)[a-z0-9._-]*", re.I)
OTHERS = {"harmony.txt", "monocypher.txt", "opus.txt", "miniaudio.txt"}
# whose text: its names in native and in .NET packages, words of it, and what in a program shows that it is inside
LICENCES = {
    "openfsd": (("license.txt", "licenses/openfsd.txt"), b"Reese Norris", None),
    "Harmony": (("license-harmony.txt", "licenses/harmony.txt"), b"Andreas Pardeike", b"HarmonyLib"),
    "MinHook": (("license-minhook.txt", "licenses/minhook.txt"), b"Tsuda Kageyu", b"MH_ERROR_ALREADY_INITIALIZED"),
    "Monocypher": (("license-monocypher.txt", "licenses/monocypher.txt"), b"Loup Vaillant", b"openfsd-adapter "),
    "Opus": (("license-opus.txt", "licenses/opus.txt"), b"Xiph.Org", b"libopus "),
    "miniaudio": (("license-miniaudio.txt", "licenses/miniaudio.txt"), b"David Reid", b"[WASAPI] "),
}
LIBRARY = ("Monocypher", "Opus", "miniaudio")
CARRIERS = {"openfsd.harmony.dll": ("Harmony",), "openfsd_adapter.dll": LIBRARY, "libopenfsd_adapter.dylib": LIBRARY}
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


CPUS = {0x0100000C: "arm64", 0x01000007: "x86_64"}
SYSTEM = re.compile(r"/usr/lib/lib[\w.+-]+|/System/Library/Frameworks/[\w./]+|@rpath/libopenfsd_[a-z]+\.dylib")


def mach(path, data):
    """What is wrong with a program or library for macOS (tools/macos/macho.py looks at the client's)."""
    if data[:4] != b"\xca\xfe\xba\xbe":
        raise Refused(f"{path}: not a macOS program or library for both processors")
    seen, bad = [], set()
    for i in range(struct.unpack_from(">I", data, 4)[0]):
        cpu, _, base, _, _ = struct.unpack_from(">IIIII", data, 8 + 20 * i)
        seen.append(CPUS.get(cpu, hex(cpu)))
        magic, _, _, _, n = struct.unpack_from("<IIIII", data, base)
        if magic != 0xFEEDFACF:
            raise Refused(f"{path}: not a macOS program or library for both processors")
        at, signed = base + 32, False
        for _ in range(n):
            cmd, size = struct.unpack_from("<II", data, at)
            cmd &= 0x7FFFFFFF
            if cmd == 0x1D:
                signed = True
            elif cmd == 0x02:  # the symbols: 16 bytes each; a debugger's have one of the upper three bits of the type
                # (0x3C: Apple's strip notes that it was there)
                off, count = struct.unpack_from("<II", data, at + 8)
                if any(t & 0xE0 and t != 0x3C for t in data[base + off + 4:base + off + 16 * count:16]):
                    bad.add("a debugger's symbols (strip it)")
            elif cmd == 0x19 and data[at + 8:at + 24].startswith(b"__DWARF"):
                bad.add("debug sections (strip it)")
            elif cmd in (0x0C, 0x18, 0x1F, 0x1C):  # a library it needs, in three ways, and where it looks
                start = at + struct.unpack_from("<I", data, at + 8)[0]
                name = data[start:data.index(b"\0", start)].decode()
                if name != "@loader_path" if cmd == 0x1C else not SYSTEM.fullmatch(name):
                    bad.add(f"it needs {name}")
            at += size
        if not signed:
            bad.add("not signed, Apple silicon would not start it")
    if sorted(seen) != sorted(CPUS.values()):
        bad.add(f"for {', '.join(seen)} only")
    return "; ".join(sorted(bad))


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


def check_dir(root, ident, allow=(), clients=None, platform="windows-x86_64"):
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
            if rel.lower().startswith("test/"):
                bad.append(f"{rel}: a test module (only a test build has it)")
                continue
            if low.startswith(CLIENTS):
                bad.append(f"{rel}: named like a client's own file")
                continue
            if not (OURS[platform].fullmatch(n) or TEXTS.fullmatch(n) or low in OTHERS or n in allow):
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
            theirs = platform == "macos" and (low.endswith(".dylib") or "." not in n)  # a program has no ending there
            if low.endswith((".exe", ".dll")) or (theirs and OURS[platform].fullmatch(n)):
                for who, (_, _, mark) in LICENCES.items():
                    if who in CARRIERS.get(low, ()) or (mark and mark in data):
                        inside.setdefault(who, rel)
                try:
                    why = mach(rel, data) if theirs else symbols(rel, data)
                except (Refused, struct.error) as e:
                    why = str(e) if isinstance(e, Refused) else "a damaged program"
                if why:
                    bad.append(f"{rel}: {why}")
            for what in sorted({what for pattern, what in forbidden if pattern.search(data)}):
                bad.append(f"{rel}: {what}")
    want = LAUNCHER.get(ident, f"openfsd-{ident}.exe") if platform != "macos" else f"openfsd-{ident}"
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
                with open(p, "rb") as f:
                    data = f.read()
                info.external_attr = (0o755 if data[:4] == b"\xca\xfe\xba\xbe" else 0o644) << 16
                z.writestr(info, data)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("dir")
    d.add_argument("dir")
    d.add_argument("id")
    d.add_argument("--platform", choices=tuple(OURS), default="windows-x86_64")
    d.add_argument("--allow")
    d.add_argument("--clients")
    k = sub.add_parser("pack")
    k.add_argument("dir")
    k.add_argument("zip")
    a = ap.parse_args()
    try:
        if a.cmd == "pack":
            pack(a.dir, a.zip)
            return 0
        allow = []
        if a.allow and os.path.isfile(a.allow):
            with open(a.allow, encoding="utf-8") as f:
                allow = [x.strip() for x in f if x.strip()]
        n, size = check_dir(a.dir, a.id, allow, a.clients, a.platform)
    except (Refused, OSError) as e:
        for line in str(e).splitlines():
            print(f"adapter-check: {line}", file=sys.stderr)
        return 1
    print(f"adapter-check: {a.id}: {n} files, {size} bytes", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
