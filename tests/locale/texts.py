# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""The English texts of locale/, for tests that look for what a program says.

    from texts import text, pattern      (sys.path has tests/locale)
    text("gui.launcher.sign_in")                      "Sign in"
    text("server.v2.welcome", callsign="EIN123")      filled in
    pattern("server.log.v2.left", callsign="EIN123")  a regular expression: any value for the rest

A shell: python3 tests/locale/texts.py KEY [NAME=VALUE...]   (--pattern KEY ...)
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOLE = re.compile(r"\{\{|\}\}|\{([a-z0-9_]+)(?::[^}]*)?\}")
_all = None


def _load():
    """The part of TOML that tools/text.c reads (tomllib came with Python 3.11)."""
    out = {}
    with open(f"{ROOT}/locale/en.toml", encoding="utf-8") as f:
        src = f.read()
    section = ""
    string = r'"""(?:[^\\]|\\.)*?"""|"(?:[^"\\\n]|\\.)*"'
    for m in re.finditer(rf'^\[([a-z0-9_.]+)\]|^([a-z0-9_]+) *= *(?:({string})|(\{{(?:{string}|[^"}}])*\}}))|^#[^\n]*$', src, re.M | re.S):
        if m.group(1):
            section = m.group(1)
        elif m.group(3):
            out[f"{section}.{m.group(2)}"] = _string(m.group(3))
        elif m.group(4):
            for form, s in re.findall(rf"([a-z]+) *= *({string})", m.group(4), re.S):
                out[f"{section}.{m.group(2)}.{form}"] = _string(s)
    return out


def _string(s):
    s = re.sub(r'^"""\r?\n?|"""$', "", s) if s.startswith('"""') else s[1:-1]
    s = re.sub(r"\\\r?\n\s*", "", s)
    return re.sub(r"\\(u[0-9a-fA-F]{4}|.)", lambda m: chr(int(m.group(1)[1:], 16)) if m.group(1)[0] == "u" else
                  {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)), s)


def raw(key, number=None):
    global _all
    if _all is None:
        _all = _load()
    if number is not None:
        key += ".one" if number == 1 else ".other"
    if key not in _all:
        raise KeyError(f"no text {key} in locale/")
    return _all[key]


def text(key, number=None, **values):
    return HOLE.sub(lambda m: m.group(0)[0] if m.group(1) is None else str(values[m.group(1)]), raw(key, number))


def pattern(key, number=None, **values):
    out, at, s = "", 0, raw(key, number)
    for m in HOLE.finditer(s):
        out += re.escape(s[at:m.start()])
        name = m.group(1)
        out += re.escape(m.group(0)[0]) if name is None else re.escape(str(values[name])) if name in values else ".*?"
        at = m.end()
    return out + re.escape(s[at:])


if __name__ == "__main__":
    args = sys.argv[1:]
    fn = pattern if args and args[0] == "--pattern" else text
    args = [a for a in args if a != "--pattern"]
    print(fn(args[0], **dict(a.split("=", 1) for a in args[1:])))
