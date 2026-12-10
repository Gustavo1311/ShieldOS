#!/usr/bin/env python3
"""Lists the texts of the commands (C++) that go through translation.
Usage: i18n_native.py   prints the ones missing from userland/i18n_en.inc and fails if there are any"""
import os, re, sys
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "userland")
MACROS = dict(re.findall(r'#define (C_\w+) "([^"]*)"', open(f"{ROOT}/ulib.h").read()))
LIT = r'(?:"(?:[^"\\]|\\.)*"|C_[A-Z]+)'
CALLS = re.compile(r'(?:u::(?:out|err|fmt|tr|ask|read_password|confirm|fdprintf|write_str)|\bprompt|need_root|power)\(')


def literals(src):
    """sequences of adjacent literals, joined the way the compiler does"""
    for m in re.finditer(rf'{LIT}(?:\s*{LIT})*', src):
        parts = re.findall(LIT, m.group(0))
        if any(p.startswith('"') for p in parts):
            yield m.start(), "".join(MACROS.get(p, p[1:-1]) if not p.startswith('"') else p[1:-1] for p in parts)


def wanted(t):
    clean = re.sub(r"\\033\[[0-9;]*m|%[-+ 0-9.*]*(?:l|ll|z)?[a-zA-Z%]|\\[a-z]", " ", t)
    return re.search(r"[A-Za-z]{3,}", clean) is not None


def collect():
    out = {}
    programs = os.path.join(ROOT, "..", "programs")  # the libraries of packages use the same translations
    for f in sorted([f"{ROOT}/{x}" for x in os.listdir(ROOT)] + [f"{programs}/{x}" for x in os.listdir(programs)]):
        if not f.endswith(".cpp") or os.path.basename(f) in ("i18n.cpp", "spi_format.cpp"):
            continue
        src = re.sub(r'(?m)^\s*(//.*|#include.*)$', "", open(f).read())
        for m in CALLS.finditer(src):  # arguments of the call, up to the closing parenthesis
            i, depth, q = m.end(), 1, False
            while depth and i < len(src):
                ch = src[i]
                if ch == "\\" and q: i += 1
                elif ch == '"': q = not q
                elif not q: depth += (ch == "(") - (ch == ")")
                i += 1
            for _, t in literals(src[m.end():i]):
                if wanted(t): out.setdefault(t, f)
        for m in re.finditer(rf'(?:return|case \w+: return|\?|:)\s*((?:{LIT}\s*)+);', src):
            for _, t in literals(m.group(1)):
                if wanted(t) and " " in t: out.setdefault(t, f)
    return out


def table():
    p = f"{ROOT}/i18n_en.inc"
    return dict(re.findall(r'(?m)^\{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\},$', open(p).read())) if os.path.exists(p) else {}


if __name__ == "__main__":
    have, miss = table(), []
    for t, f in collect().items():
        if t not in have: miss.append((f, t))
    spec = r"%[-+ 0-9.*]*(?:ll|l|z)?[a-zA-Z%]"
    bad = [k for k, v in have.items() if re.findall(spec, k) != re.findall(spec, v)]
    for f, t in miss: print(f"{f}\t{t}")
    for k in bad: print("DIFFERENT FORMAT\t" + k)
    sys.exit(1 if miss or bad else 0)
