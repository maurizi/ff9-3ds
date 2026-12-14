#!/usr/bin/env python3
"""Memoria's widescreen scene fixes, each tried at the 3DS's 400 columns (docs/widescreen.md, port/game/field_wide.c).

For every entry (a field at Memoria's story counter and map index), the PC host plays the scene three times: sharp
(the PS1's 320 columns), wide, and wide with the fixes off (FF9_WIDE_NOFIX=1), pressing Cross every 60 frames
through its dialogue. Per case:
  reached   the fix's own log line in the wide run ("wide: field ..."), or not
  margins   frames where the margins differ between wide and unfixed wide (what the fix changed in view)
  a montage build/wide_scenes/CASE.png of the frames where they differ most: sharp | wide | unfixed
Needs the host build (make pc), the sweep's field scenarios (tools/sweep.py gen: their discs and story values) and
the disc data, as any host run.
    tools/wide_scenes.py [--only REGEX] [--frames N] [-j N]
"""
import argparse, json, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "wide_scenes")
HOST = os.path.join(ROOT, "build", "pc", "ff9ds")
SWEEP = os.path.join(ROOT, "build", "sweep", "cfg", "fields")

# (name, field, story or None (the sweep's), map index or None, what Memoria fixes there). The map indexes that start
# a scene were found by trying them: 1 the ATEs in 1901 and 2173, -1 field 1550's (its script tests it).
CASES = [
    # start positions
    ("start_1811", 1811, 7200, None, "Vivi visible too soon"),
    ("start_1816", 1816, 7200, None, "the dock: Beatrix visible too soon"),
    ("start_1901", 1901, 7550, 1, "Eiko's ATE: Gilgamesh between two columns"),
    ("start_2105", 2105, 8800, None, "Baku and Marcus visible too soon"),
    ("start_2173", 2173, 9050, 1, "Quina ashore ATE: the guard seen too soon"),
    ("start_2211", 2211, 9200, None, "Kuja's ATE: Zorn and Thorn"),
    ("start_2600", 2600, 10700, None, "Dagger appears in frame"),
    ("start_2651", 2651, 10890, None, "Mikoto appears in frame"),
    # walk targets
    ("walk_1815", 1815, 7070, None, "Steiner visible on the dock"),
    ("walk_1861", 1861, None, None, "Eiko in the pub not going far enough"),
    ("walk_1901", 1901, 7550, 1, "Quina chasing Gilgamesh not far enough"),
    ("walk_2173", 2173, 9050, 1, "the guards not leaving the scene"),
    ("walk_1550", 1550, 5500, -1, "Quina runs to eat the Moogle"),
    # camera bounds, flags
    ("bounds_2220", 2220, None, None, "Desert Palace: the hidden path seen too soon"),
    ("flags_103", 103, None, None, "the square's NPCs hidden off the PS1's screen"),
    # whole scenes 4:3
    ("narrow_150", 150, None, 325, "Zidane infiltrates the castle: the Alex text"),
    ("narrow_254", 254, None, 26, "Evil Forest movie"),
    ("narrow_352", 352, None, 3, "Dali: Vivi seen before he sleeps"),
    ("narrow_615", 615, 3140, 58, "Lindblum tower scene, part 2"),
    ("narrow_1554_6300", 1554, 6300, None, "roots movie"),
    ("narrow_1554_6305", 1554, 6305, None, "roots movie"),
    ("narrow_1602", 1602, None, 16, "Madain Sari at night, eavesdropping"),
    ("narrow_1652_6700", 1652, 6700, None, "Iifa's entrance"),
    ("narrow_1652_6710", 1652, 6710, None, "Iifa's entrance"),
    ("narrow_1807_8500", 1807, 8500, None, "Cid's arrival at Alexandria's attack"),
    ("narrow_1807_8600", 1807, 8600, None, "Cid's arrival at Alexandria's attack"),
    ("narrow_2007_8340", 2007, 8340, None, "Alexandria Castle changing, movie"),
    ("narrow_2007_8400", 2007, 8400, None, "Alexandria Castle changing, movie"),
    ("narrow_2404", 2404, None, 25, "Baku seen on the docks too soon"),
    ("narrow_2705", 2705, None, -1, "Pandemonium, you're not alone"),
    ("narrow_2706", 2706, None, -1, "Pandemonium, you're not alone"),
    ("narrow_2707", 2707, None, -1, "Pandemonium, you're not alone"),
    ("narrow_2708", 2708, None, -1, "Pandemonium, you're not alone"),
    ("narrow_2711", 2711, None, 0, "Pandemonium, the line after Kuja"),
    ("narrow_2905", 2905, 11620, None, "Memoria's pink castle, movie"),
]


def sweep_cfg(field):
    for f in sorted(os.listdir(SWEEP)):
        if re.match(rf"f0*{field}_d\d\.cfg$", f):
            return open(os.path.join(SWEEP, f)).read()
    return None


def cfg_for(field, story, index, extra=""):
    base = sweep_cfg(field)
    if base is None:
        return None
    lines = [l for l in base.splitlines() if l and not l.startswith("#")]
    if story is not None:
        lines = [l for l in lines if not l.startswith("story=")] + [f"story={story}"]
    if index is not None:
        v = index & 0xFFFF
        lines += [f"event.2={v & 0xFF}", f"event.3={v >> 8}"]
    return "\n".join(lines) + "\n" + extra


def run(case_dir, cfg, mode, frames):
    d = os.path.join(case_dir, mode)
    os.makedirs(os.path.join(d, "build"), exist_ok=True)
    for a, b in (("disks", os.path.join(ROOT, "disks")), ("build/psxrel.bin", os.path.join(ROOT, "build", "psxrel.bin"))):
        p = os.path.join(d, a)
        if not os.path.lexists(p):
            os.symlink(b, p)
    open(os.path.join(d, "s.cfg"), "w").write(cfg)
    env = dict(os.environ, FF9_SET="sharp=1" if mode == "sharp" else "sharp=2")
    if mode == "nofix":
        env["FF9_WIDE_NOFIX"] = "1"
    env["FF9_WIDE_ACTORLOG"] = "1"
    press = ",".join(f"CROSS@{f}+2" for f in range(700, frames, 60))
    with open(os.path.join(d, "log"), "w") as lg:
        subprocess.run(["timeout", "900", HOST, "--scenario", "s.cfg", "--frames", str(frames), "--press", press,
                        "--dump", "10"], cwd=d, env=env, stdout=lg, stderr=subprocess.STDOUT)
    return d


def margins_diff(a, b):
    """mean absolute difference of two 400x240 frames in their margins (the 40 columns each side)"""
    pa, pb = a.load(), b.load()
    s = n = 0
    for y in range(0, 240, 3):
        for x in list(range(0, 40, 3)) + list(range(360, 400, 3)):
            ca, cb = pa[x, y], pb[x, y]
            s += abs(ca[0] - cb[0]) + abs(ca[1] - cb[1]) + abs(ca[2] - cb[2])
            n += 1
    return s / n


def case(c, frames):
    from PIL import Image
    name, field, story, index, what = c
    cfg = cfg_for(field, story, index)
    if cfg is None:
        return {"name": name, "error": "no sweep scenario for the field"}
    case_dir = os.path.join(OUT, name)
    shutil.rmtree(case_dir, ignore_errors=True)
    modes = ("wide", "nofix", "sharp")
    with ThreadPoolExecutor(3) as ex:
        dirs = dict(zip(modes, ex.map(lambda m: run(case_dir, cfg, m, frames), modes)))
    log = open(os.path.join(dirs["wide"], "log"), errors="replace").read()
    def in_margin(mode):
        """frames each script's actor stood where only the wide view sees it (the mask's black there not counted:
        what the margins show, the run's frames)"""
        t = open(os.path.join(dirs[mode], "log"), errors="replace").read()
        c = {}
        for m in re.finditer(r"^wide-actor field (\d+) sid (\d+) uid \d+ side (-?\d+)", t, re.M):
            k = f"{m[1]}:{m[2]}"
            c[k] = c.get(k, 0) + 1
        return c
    applied = sorted(set(re.findall(r"^wide: field .*$", log, re.M)))
    ready = re.findall(r"scenario field ready: (\d+)", log)
    fatal = re.findall(r"^.*FATAL.*$", log, re.M)
    scores = []
    fr = lambda m, f: os.path.join(dirs[m], "build", "frames", f)
    for f in sorted(os.listdir(os.path.join(dirs["wide"], "build", "frames"))):
        if not os.path.exists(fr("nofix", f)):
            continue
        a, b = Image.open(fr("wide", f)).convert("RGB"), Image.open(fr("nofix", f)).convert("RGB")
        if a.size != (400, 240) or b.size != (400, 240):
            continue
        scores.append((margins_diff(a, b), f))
    changed = [s for s in scores if s[0] > 2]
    pick = sorted(sorted(scores, reverse=True)[:4], key=lambda s: s[1])
    if not pick:
        pick = [(0, f) for f in sorted(os.listdir(os.path.join(dirs["wide"], "build", "frames")))[-1:]]
    sheet = Image.new("RGB", (1230, 250 * len(pick)), (255, 0, 255))
    for i, (_, f) in enumerate(pick):
        for j, m in enumerate(("sharp", "wide", "nofix")):
            if os.path.exists(fr(m, f)):
                im = Image.open(fr(m, f)).convert("RGB")
                sheet.paste(im, (j * 410 + (400 - im.size[0]) // 2, i * 250 + (240 - im.size[1]) // 2))
    sheet.save(os.path.join(OUT, name + ".png"))
    for m in dirs.values():
        shutil.rmtree(os.path.join(m, "build", "frames"), ignore_errors=True)
    return {"name": name, "field": field, "what": what, "fields_entered": ready, "applied": applied,
            "in_margin_wide": in_margin("wide"), "in_margin_nofix": in_margin("nofix"),
            "margin_frames_changed": len(changed), "frames": [p[1][6:12] for p in pick], "fatal": fatal[:1]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", help="cases whose name matches")
    ap.add_argument("--frames", type=int, default=5000)
    ap.add_argument("-j", type=int, default=15, help="cases at once (each runs three)")
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    todo = [c for c in CASES if not a.only or re.search(a.only, c[0])]
    with ThreadPoolExecutor(max(1, a.j // 3) or 1) as ex:
        for r in ex.map(lambda c: case(c, a.frames), todo):
            print(json.dumps(r), flush=True)


if __name__ == "__main__":
    sys.exit(main())
