#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Every option of --help that has a value takes one.

Runs `openfsd OPTION VALUE --help`: the server reads its options in order, so
an option that is unknown, or that leaves its value to be read as the next
option, ends with status 2 before it comes to --help. Starts no server.
Standard library only.

usage: python3 tests/contract/options_check.py ./openfsd
"""
import re, subprocess, sys

# For those that look at the value at once.
VALUE = {"--log-level": "info", "--role": "all", "--relay-policy": "auto"}


def main():
    exe = sys.argv[1]
    text = subprocess.run([exe, "--help"], capture_output=True, text=True, check=True).stdout
    options = text.split("\nopenfsd migrate", 1)[0]
    names = sorted(set(re.findall(r"^  (--[a-z0-9-]+) (?:[A-Z]|on\||0\|)", options, re.M)))
    bad = 0
    for name in names:
        p = subprocess.run([exe, name, VALUE.get(name, "1"), "--help"], capture_output=True, text=True)
        if p.returncode != 0:
            bad += 1
            print(f"FAIL {name}: exit status {p.returncode}")
    if len(names) < 40:
        bad += 1
        print(f"FAIL only {len(names)} options found in --help")
    print(f"options: {'FAILED' if bad else 'ok'} ({len(names)} options with a value)")
    return 1 if bad else 0


sys.exit(main())
