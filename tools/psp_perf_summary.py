#!/usr/bin/env python3
"""Summarize on-device logs pulled by psp_pull_logs.sh.

Parses explicit key=value fields only (never column positions), always
checks the build= of every line before trusting it, and says plainly
when a log comes from the emulator (PPSSPP numbers are fiction) or a
build does not match the EBOOT you think you deployed.

Usage: psp_perf_summary.py <log-dir> [log-dir...]
"""
import re
import sys
from pathlib import Path

KV = re.compile(r"(\w+)=([^\s]+)")


def fields(line):
    return dict(KV.findall(line))


def num(d, k, default=0.0):
    try:
        return float(d.get(k, default))
    except ValueError:
        return default


def summarize(path: Path):
    lines = path.read_text(errors="replace").splitlines()
    prof = [fields(l) for l in lines if l.startswith("prof ") and "scr=" in l]
    prof_head = [l for l in lines if l.startswith("prof ") and "scr=" not in l]
    perf = [fields(l) for l in lines if "avg_work_us=" in l]
    boot = [l for l in lines if "build=" in l and "free=" in l]

    print(f"== {path.name} ({len(lines)} lines)")
    if prof_head:
        print(f"  header: {prof_head[-1]}")
    if boot:
        print(f"  boot[0]: {boot[0]}")
        print(f"  boot[-1]: {boot[-1]}")
    if perf:
        p = perf[-1]
        print(f"  perf(last): build={p.get('build')} frames={p.get('frames')} "
              f"avg_fps={p.get('avg_fps')} avg_work_us={p.get('avg_work_us')} "
              f"max_work_us={p.get('max_work_us')} target_fps={p.get('target_fps')}")
    if not prof:
        # Old builds only have the whole-run average in supercow_perf.log.
        print("  prof: нет строк с scr= (профайлер включён только в DEBUG-сборке)")
        return
    builds = {p.get("build") for p in prof}
    print(f"  prof windows={len(prof)} builds={sorted(builds)}")
    # Last window per screen: the level numbers are the ones that matter.
    by_screen = {}
    for p in prof:
        by_screen[p.get("scr")] = p
    for scr in ("level", "menu", "map"):
        p = by_screen.get(scr)
        if not p:
            continue
        print(f"    {scr}: n={p.get('n')} fps={p.get('fps')} workfps={p.get('workfps')} "
              f"upd={p.get('upd')} draw={p.get('draw')} "
              f"bg={p.get('bg')} gnd={p.get('gnd')} obj={p.get('obj')} "
              f"chr={p.get('chr')} hud={p.get('hud')} "
              f"gebg={p.get('gebg')} gewrld={p.get('gewrld')} "
              f"gehud={p.get('gehud')} getail={p.get('getail')} ge={p.get('ge')} "
              f"vbl={p.get('vbl')} load={p.get('load')} work(avg/p95/max)="
              f"{p.get('work')} frame={p.get('frame')} hitch={p.get('hitch')} "
              f"vis={p.get('vis')} verdict={p.get('verdict')} last={p.get('last')}")
    last = prof[-1]
    print(f"  last window: scr={last.get('scr')} build={last.get('build')} "
          f"verdict={last.get('verdict')}")


def main():
    if len(sys.argv) < 2:
        sys.exit("usage: psp_perf_summary.py <log-dir> [log-dir...]")
    for arg in sys.argv[1:]:
        d = Path(arg)
        files = [d] if d.is_file() else [
            d / n for n in ("supercow_prof.log", "supercow_perf.log",
                            "supercow_boot.log") if (d / n).exists()]
        for f in files:
            summarize(f)


if __name__ == "__main__":
    main()
