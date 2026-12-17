#!/usr/bin/env python3
import pathlib, sys
from project_paths import data_root

base = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else data_root() / "levels"
levels = sorted(base.glob("*/*.lev"))
errors = []
for lev in levels:
    if b"groundlayer0=" not in lev.read_bytes():
        errors.append((str(lev), "no groundlayer0"))
print(f"levels={len(levels)}")
if errors:
    for p, e in errors:
        print("ERROR", p, e)
    sys.exit(1)
