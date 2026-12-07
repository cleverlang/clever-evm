#!/usr/bin/env python3
"""Writes the small package in which one law is proven on its own.

    tools/law_pkg.py LAWS NAME OUT FILE...

LAWS is a law file of src/laws/ (laws.clvr, jit_laws.clvr, precomp_laws.clvr), NAME one of
its laws and FILE... the shipped modules' files it is about, by basename (u256, gas, ...).
OUT gets clever.toml, a copy of each FILE and the law file with only NAME kept (the preamble,
i.e. the package line and the helpers before the first law, stays). Every file goes into the
one flat root module, so the `import self.<module>.*` lines of the src/ layout are dropped
and nothing else changes: the law is about the very code that ships.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMPORT = re.compile(r"^(?:public )?import self\.[^\n]*\n", re.M)


def shipped(base):
    found = glob.glob(os.path.join(ROOT, "src", "**", base + ".clvr"), recursive=True)
    if len(found) != 1:
        sys.exit(f"law_pkg: expected one src/**/{base}.clvr, found {found}")
    return found[0]


def extract(laws, name):
    s = open(laws).read()
    head = s[:s.index("\nlaw ")]
    blocks = re.split(r"(?=^law )", s, flags=re.M)
    body = [b for b in blocks if b.startswith(f"law {name}(")]
    if not body:
        sys.exit(f"law_pkg: no law {name} in {laws}")
    # a law ends at the next section rule (`// ----` or `// ====`)
    return head + "\n" + re.split(r"\n(?=// (?:----|====))", body[0])[0] + "\n"


def main():
    laws, name, out, files = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "clever.toml"), "w") as fp:
        fp.write('[package]\nname = "evm"\n')
    for base in files:
        with open(os.path.join(out, base + ".clvr"), "w") as fp:
            fp.write(IMPORT.sub("", open(shipped(base)).read()))
    with open(os.path.join(out, os.path.basename(laws)), "w") as fp:
        fp.write(IMPORT.sub("", extract(laws, name)))


if __name__ == "__main__":
    main()
