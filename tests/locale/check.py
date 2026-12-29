#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
"""make text-check: locale/ against the code (locale/README.md).

  check.py                 everything below; fails when something is found
  check.py --left [PATH]   the texts for people that are still written in the code (in PATH)
  check.py --left --all [PATH]   also single words, which may be names of things

- install.sh has the texts of locale/
- every text is used, and every key the code names is there
- no text for people is written in the code: a string with two words is one, unless
  tests/locale/allowed.txt says why it is not
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.chdir(ROOT)
BUILD = os.environ.get("BUILD", "build")
ARGS = os.environ.get("TEXT_ARGS", "").split()
SOURCES = ("src/", "adapters/native/", "adapters/coreclr/", "adapters/managed/src/", "adapters/managed/voice/", "adapters/clients/")
SKIP = re.compile(r"(^|/)(tests?|tools|standin)/|^adapters/.*/tests/")

STRING = re.compile(
    r'//[^\n]*|/\*.*?\*/|(?P<verb>[$]?@[$]?"(?:[^"]|"")*")|(?P<s>[$]?"(?:[^"\\\n]|\\.)*")|\'(?:[^\'\\\n]|\\.)*\'', re.S)
TWO_WORDS = re.compile(r"[A-Za-z][a-z']+[,;:.]? +(?:[A-Za-z][a-z']+|a|I)\b")
ONE_WORD = re.compile(r"^[A-Z][a-z]{2,}(?:\u2026|\.\.\.|[.:?!])?$")
SQL = re.compile(r"^\s*(SELECT|INSERT|UPDATE|DELETE|CREATE|ALTER|DROP|PRAGMA|BEGIN|COMMIT|ROLLBACK|WITH|VACUUM|ATTACH|FROM|WHERE|"
                 r"SET|VALUES|ORDER BY|GROUP BY|LIMIT|ON CONFLICT|AND|OR|JOIN|LEFT|LOCK|SAVEPOINT|RELEASE)\b")
CS_TEXT = re.compile(r"(?:(?<![.\w])|(?<=\bOpenfsd\.)|(?<=\bAdapters\.))Text\.([A-Z]\w*)")  # not field.Text.Length
NEVER = re.compile(r"^\s*#\s*(include|error|pragma)")


def sources(under):
    out = subprocess.run(["git", "ls-files", "-co", "--exclude-standard", *SOURCES], capture_output=True, text=True, check=True).stdout
    for p in sorted(set(out.split("\n"))):
        if p.endswith((".c", ".h", ".cs", ".js", ".m")) and not SKIP.search(p) and p.startswith(under) and os.path.exists(p):
            yield p


def allowed():
    rules = []
    with open("tests/locale/allowed.txt", encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) != 3:
                sys.exit(f"tests/locale/allowed.txt:{n}: FILE<tab>TEXT<tab>WHY is expected")
            rules.append([parts[0], parts[1], 0, n])
    return rules


def literals(path):
    with open(path, encoding="utf-8", newline="") as f:
        text = f.read()
    for m in STRING.finditer(text):
        s = m.group("s") or m.group("verb")
        if s is None:
            continue
        start = text.rfind("\n", 0, m.start()) + 1
        if NEVER.match(text[start:text.find("\n", m.start())]):
            continue
        yield text.count("\n", 0, m.start()) + 1, s


def left(under="", singles=False):
    rules, found = allowed(), []
    for path in sources(under):
        for line, s in literals(path):
            body = s.strip('$@"')
            if not (TWO_WORDS.search(body) or (singles and ONE_WORD.match(body))) or SQL.match(body):
                continue
            for r in rules:
                if re.fullmatch(r[0], path) and (r[1] == "*" or r[1] in body):
                    r[2] += 1
                    break
            else:
                found.append(f"{path}:{line}: {s[:140]}")
    if not under:
        found += [f"tests/locale/allowed.txt:{r[3]}: allows nothing any more: {r[0]}" for r in rules if r[2] == 0]
    return found


def pasted(code):
    """Is a key made by a macro of the C code? Its name is then in pieces: "voice_key_##name" with the name in the macro's
    call, or "key##_speaker" with the rest of the key there."""
    heads = set(re.findall(r"\b([a-z][a-z0-9_]*_)##\w+(?:##(_[a-z0-9_]+))?", code))
    tails = set(re.findall(r"\b\w+##(_[a-z0-9_]+)", code))
    words = set(re.findall(r"\b[a-z][a-z0-9_]*\b", code))

    def made(key):
        for head, tail in heads:
            if len(key) > len(head) + len(tail) and key.startswith(head) and key.endswith(tail) \
                    and key[len(head):len(key) - len(tail)] in words:
                return True
        return any(key.endswith(t) and key[:-len(t)] in words for t in tails)
    return made


def keys():
    out = subprocess.run([f"{BUILD}/tools/text", *ARGS, "--sh-check", "install.sh", "--keys"], capture_output=True, text=True)
    if out.returncode != 0:
        return [out.stderr.strip()]
    found, code, cs_code = [], "", ""
    for p in sources(""):
        with open(p, encoding="utf-8") as f:
            text = f.read() + "\n"
        code += text
        cs_code += text if p.endswith(".cs") else ""
    made = pasted(code)
    c_words, cs_words = set(re.findall(r"\b[a-z][a-z0-9_]*_[a-z0-9_]+\b", code)), set(CS_TEXT.findall(cs_code))
    with open("install.sh", encoding="utf-8") as f:
        sh = re.sub(r"(?s)# BEGIN TEXTS.*?# END TEXTS\n", "", f.read())
    sh = re.sub(r"(?m)^\s*#.*$", "", sh)
    sh_words = set(re.findall(r"\bT_[a-z0-9_]+", sh))
    names = {"c": set(), "sh": set(), "cs": set()}
    for row in out.stdout.splitlines():
        key, c, s, cs, where = row.split("\t")
        names["c"].add(c)
        names["cs"].add(cs)
        live = key.split(".")[1] == "live" and f"tx_{key.split('.')[0]}_live" in code
        if s != "-":
            names["sh"].add("T_" + s)
            if not {"T_" + s, f"T_{s}_one"} & sh_words:
                found.append(f"{where}: {key} is not used (T_{s} in install.sh)")
        elif c not in c_words and cs not in cs_words and not live and not made(c):
            found.append(f"{where}: {key} is not used ({c} in C, Text.{cs} in C#)")
    for w in sorted(sh_words):
        if w.endswith("_"): # "T_help_$1"
            known = any(n.startswith(w) for n in names["sh"])
        else:
            known = w in names["sh"] or re.sub(r"_(one|other)$", "", w) in names["sh"]
        if not known:
            found.append(f"install.sh: {w} is not in locale/")
    for w in sorted(cs_words - names["cs"] - {"Language", "Tags", "Find", "Use", "Now", "InEnglish"}):
        found.append(f"C#: Text.{w} is not in locale/")
    return found


def main():
    a = sys.argv[1:]
    if a and a[0] == "--left":
        singles = "--all" in a
        found = left(next((x for x in a[1:] if x != "--all"), ""), singles)
        print("\n".join(found))
        print(f"{len(found)} left", file=sys.stderr)
        return 0
    found = keys() + left()
    for f in found[:200]:
        print("text-check:", f, file=sys.stderr)
    print("text-check:", f"{len(found)} problems" if found else "ok")
    return 1 if found else 0


sys.exit(main())
