#!/usr/bin/env python3
"""Prints src/laws.clvr with only the law NAME kept (the preamble, i.e. the package line and
the helpers before the first law, stays): tools/prove_laws.sh proves each law alone.

    tools/law_extract.py NAME
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    name = sys.argv[1]
    s = open(os.path.join(ROOT, "src", "laws.clvr")).read()
    head = s[:s.index("\nlaw ")]
    blocks = re.split(r"(?=^law )", s, flags=re.M)
    body = [b for b in blocks if b.startswith(f"law {name}(")]
    if not body:
        sys.exit(f"no law {name}")
    print(head + "\n" + re.split(r"\n(?=// ----)", body[0])[0])


if __name__ == "__main__":
    main()
