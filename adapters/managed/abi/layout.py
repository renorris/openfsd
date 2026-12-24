#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""The memory layout of every struct in src/adapter/adapter.h, as the Windows compilers see it.

usage: layout.py [--check]

Reads the struct declarations from the header, has the mingw-w64 compilers for x86 and x64 evaluate
sizeof and offsetof for each field, and writes layout.tsv beside this script (struct, field, x86, x64;
the field "*" is the size). --check compares instead of writing. The .NET tests hold the C# structs
against the same table, for both pointer sizes, so a change in the header cannot go unnoticed.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
HEADER = HERE.parents[2] / "src" / "adapter" / "adapter.h"
TABLE = HERE / "layout.tsv"
COMPILERS = ("i686-w64-mingw32-gcc", "x86_64-w64-mingw32-gcc")


def structs(text):
    """[(struct, [field, ...])] in the header's order."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    out = []
    for body, name in re.findall(r"typedef\s+struct\s*\{(.*?)\}\s*(\w+)\s*;", text, re.S):
        fields = []
        for decl in body.split(";"):
            decl = " ".join(decl.split())
            if not decl:
                continue
            fn = re.search(r"\(\s*\*\s*(\w+)\s*\)", decl)
            if fn:
                fields.append(fn.group(1))
                continue
            first, *more = decl.split(",")
            for d in [first] + more:
                fields.append(re.search(r"(\w+)\s*(\[[^\]]*\])?\s*$", d.strip()).group(1))
        out.append((name, fields))
    return out


def evaluate(cc, exprs):
    src = '#include "adapter/adapter.h"\nconst unsigned layout_table[] = {\n' + ",\n".join(exprs) + "};\n"
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / "layout.c"
        c.write_text(src)
        asm = subprocess.run([cc, "-std=c99", "-I", str(HEADER.parents[1]), "-S", "-o", "-", str(c)],
                             check=True, capture_output=True, text=True).stdout
    values = [int(v, 0) for v in re.findall(r"^\s*\.long\s+(\S+)\s*$", asm.split("layout_table:", 1)[1], re.M)]
    if len(values) != len(exprs):
        raise SystemExit(f"{cc}: {len(values)} values for {len(exprs)} expressions")
    return values


def main():
    rows, exprs = [], []
    for name, fields in structs(HEADER.read_text()):
        rows.append((name, "*"))
        exprs.append(f"(unsigned)sizeof({name})")
        for f in fields:
            rows.append((name, f))
            exprs.append(f"(unsigned)offsetof({name}, {f})")
    cols = [evaluate(cc, exprs) for cc in COMPILERS]
    text = "struct\tfield\tx86\tx64\n" + "".join(
        f"{s}\t{f}\t{a}\t{b}\n" for (s, f), a, b in zip(rows, *cols))
    if "--check" in sys.argv[1:]:
        if not TABLE.exists() or TABLE.read_text() != text:
            raise SystemExit("adapters/managed/abi/layout.tsv does not match src/adapter/adapter.h: "
                             "run layout.py, then bring adapters/managed/src/Openfsd.Adapters/OaNative.cs in line")
        print(f"layout.tsv matches adapter.h ({len(rows)} entries)")
    else:
        TABLE.write_text(text)
        print(f"wrote {TABLE} ({len(rows)} entries)")


if __name__ == "__main__":
    main()
