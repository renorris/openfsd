#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""gates.py DIR...: a hook placed with Gate never lets the client's own code run, whatever it returns. One that
returns something else than false was meant for Pass, and the client's code would silently never run. Reads
the C# sources of the shared part or of one glue; each DIR is looked at by itself."""
import pathlib
import re
import sys


def clean(s):
    """The source without comments, and with the text of its strings kept only where it is a plain word."""
    def one(m):
        t = m.group(0)
        if t.startswith("/"):
            return " "
        return t if re.fullmatch(r'"\w*"', t) else '"?"'
    return re.sub(r'//[^\n]*|/\*.*?\*/|@"(?:[^"]|"")*"|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'', one, s, flags=re.S)


def end(s, i):
    """The index behind the bracket that closes the one at i."""
    depth = 0
    for j in range(i, len(s)):
        depth += (s[j] in "([{") - (s[j] in ")]}")
        if depth == 0:
            return j + 1
    raise SystemExit("gates.py: a bracket is never closed")


def split(s):
    """The arguments of a call or a declaration."""
    out, depth, at = [], 0, 0
    for i, c in enumerate(s):
        depth += (c in "([{<") - (c in ")]}>")
        if c == "," and depth <= 0:
            out.append(s[at:i].strip())
            at = i + 1
    return out + [s[at:].strip()]


def classes(s):
    """(name, start, end) of every class."""
    for m in re.finditer(r"\bclass\s+(\w+)[^{;]*\{", s):
        yield m.group(1), m.end() - 1, end(s, m.end() - 1)


def methods(s, a, z):
    """name -> [(what it returns, parameters, body)] in s[a:z]."""
    out = {}
    for m in re.compile(r"\bstatic\s+([\w.<>\[\], ]+?)\s+(\w+)\s*\(").finditer(s, a, z):
        close = end(s, m.end() - 1)
        rest = re.match(r"\s*(=>|\{)", s[close:])
        if not rest:
            continue
        start = close + rest.end()
        body = "return " + s[start:s.index(";", start) + 1] if rest.group(1) == "=>" else s[start - 1:end(s, start - 1)]
        out.setdefault(m.group(2), []).append((m.group(1), split(s[m.end():close - 1]), body))
    return out


def check(folder):
    found = {}  # class -> methods, over the files a partial class has
    texts = []
    for f in sorted(pathlib.Path(folder).rglob("*.cs")):
        if {"obj", "bin"} & set(f.parts):
            continue
        s = clean(f.read_text(encoding="utf-8-sig"))
        texts.append((f, s))
        for name, a, z in classes(s):
            for k, v in methods(s, a, z).items():
                found.setdefault(name, {}).setdefault(k, []).extend(v)
    hooks = {}  # (class, hook) -> where it is placed
    # A helper that hands a hook's name on to Gate: the place of that parameter.
    helpers = {}
    for name, all_of in found.items():
        for k, versions in all_of.items():
            for _, params, body in versions:
                names = [re.split(r"[\s=]+", re.sub(r"\s*=.*", "", p).strip())[-1] for p in params if p]
                for m in re.finditer(r"\.\s*Gate\s*\(", body):
                    args = split(body[m.end():end(body, m.end() - 1) - 1])
                    if len(args) > 2 and args[2] in names:
                        t = re.fullmatch(r"typeof\((\w+)\)", args[1])
                        helpers[name, k] = names.index(args[2]), t.group(1) if t else name
    for f, s in texts:
        for m in re.finditer(r"\.\s*Gate\s*\(", s):
            args = split(s[m.end():end(s, m.end() - 1) - 1])
            for i, a in enumerate(args[:-1]):
                t = re.fullmatch(r"typeof\((\w+)\)", a)
                if t and args[i + 1].startswith('"'):
                    hooks[t.group(1), args[i + 1].strip('"')] = f
        for name, a, z in classes(s):
            for (owner, k), (at, target) in helpers.items():
                if owner != name:
                    continue
                for m in re.compile(r"(?<![\w.])" + k + r"\s*\(").finditer(s, a, z):
                    args = split(s[m.end():end(s, m.end() - 1) - 1])
                    if len(args) > at and args[at].startswith('"'):
                        hooks[target, args[at].strip('"')] = f
    bad = 0
    for (name, hook), f in sorted(hooks.items()):
        if not found.get(name, {}).get(hook):
            print(f"{f}: the gate {name}.{hook} is not there")
            bad += 1
        for returns, _, body in found.get(name, {}).get(hook, []):
            wrong = [r for r in re.findall(r"\breturn\b\s*([^;]*);", body) if r.strip() != "false"] if returns == "bool" else []
            if wrong:
                print(f"{f}: the gate {name}.{hook} returns {' and '.join(wrong)}: a gate never runs the client's code, use Pass")
                bad += 1
    if not hooks:
        print(f"{folder}: no gate found, so nothing was checked")
        bad += 1
    return len(hooks), bad


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    total = [check(d) for d in sys.argv[1:]]
    if any(b for _, b in total):
        raise SystemExit(1)
    print(f"gates.py: {sum(n for n, _ in total)} gates, none returns anything but false")
