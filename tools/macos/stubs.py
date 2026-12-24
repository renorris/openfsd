#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""The libraries of stubs.txt as linkers read them: text files that name what is in a library, no code.

    tools/macos/stubs.py DIR      writes DIR/usr/lib/libobjc.tbd and DIR/Frameworks/NAME.framework/NAME.tbd
    tools/macos/stubs.py --check SDK     on a Mac: is every symbol where stubs.txt says?
"""
import re
import sys
from pathlib import Path


def libraries():
    lib = None
    for line in (Path(__file__).parent / "stubs.txt").read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        if line.startswith(" "):
            lib[3].extend(line.split())
        else:
            if lib:
                yield lib
            name, path, compat = line.split()
            lib = (name, path, compat, [])
    yield lib


def write(out):
    for name, path, compat, symbols in libraries():
        f = out / "usr/lib/libobjc.tbd" if name == "libobjc" else out / f"Frameworks/{name}.framework/{name}.tbd"
        f.parent.mkdir(parents=True, exist_ok=True)
        listed = ", ".join(f"'{s}'" for s in symbols)
        f.write_text(f"""--- !tapi-tbd
tbd-version:     4
targets:         [ x86_64-macos, arm64-macos ]
install-name:    '{path}'
current-version: {compat}
compatibility-version: {compat}
exports:
  - targets:         [ x86_64-macos, arm64-macos ]
    symbols:         [ {listed} ]
...
""")


def check(sdk):
    missing = 0
    for name, path, _, symbols in libraries():
        f = sdk / "usr/lib/libobjc.A.tbd" if name == "libobjc" else \
            sdk / f"System/Library/Frameworks/{name}.framework/{name}.tbd"
        text = f.read_text()  # with the libraries it passes on, such as CoreServices' own parts
        if f"'{path}'" not in text and path not in text:
            print(f"DIFFERS  {name} is not {path}")
            missing += 1
        words = set(re.findall(r"[A-Za-z0-9_$.]+", text))
        for s in symbols:
            bare = re.sub(r"^_OBJC_(META)?CLASS_\$_", "", s)
            if s not in words and bare not in words:
                print(f"DIFFERS  {name} has no {s}")
                missing += 1
    print(f"stubs: {missing} symbols are not where stubs.txt says")
    return missing


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--check":
        sys.exit(check(Path(sys.argv[2])) != 0)
    if len(sys.argv) != 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    write(Path(sys.argv[1]))
