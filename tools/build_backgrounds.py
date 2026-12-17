#!/usr/bin/env python3
"""Parse the original backgrounds.txt into a compact PSP binary + textures.

The original (CGameLevel.InitLevelBacks) reads 20 named background sets
from game-data/game/data/backgrounds.txt in order; each set is 2..8
planes (texture/speed/vertical/wind/...).  The shipped port hardcoded a
3-layer approximation; this tool generates the faithful table:

  assets-psp/levelbacks/backgrounds.bin   (SCBG, see below)
  assets-psp/levelbacks/<name>.4444       (converted textures, <=512px)

SCBG layout (little endian):
  char[4] "SCBG", u16 version=1, u16 set_count, u16 tex_count
  tex_count x { u16 name_len, u8 name[name_len] }
  per set: u8 plane_count
    per plane: u16 tex_index, f32 speed, f32 vertical, f32 wind,
               f32 vertdelta, f32 width, f32 height, f32 distance,
               u8 flags (bit0 single, bit1 noblend), u8 r,g,b,a,
               u16 zastup_up, u16 zastup_down
width/height 0 = use the texture's own (converted) size at runtime.
"""
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from xbox_art import pixels as xbox_pixels, write_texture
from jpga_convert import write_raw4444_swizzled  # noqa: E402
from project_paths import ROOT as _ROOT, data_root  # noqa: E402
from PIL import Image  # noqa: E402

ROOT = _ROOT
DATA = data_root()
OUT = ROOT / "assets-psp/levelbacks"


def parse_bool(v):
    return v.strip().lower() in ("true", "1", "yes")


def parse_sets():
    text = (DATA / "backgrounds.txt").read_bytes().decode("cp1251")
    sets = []
    cur_set = None
    plane = None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("//"):
            continue
        if line.startswith("[") and line.endswith("/]") and not line.startswith("[/"):
            cur_set = []
            sets.append(cur_set)
            plane = None
            continue
        if line.startswith("[/"):
            cur_set = None
            plane = None
            continue
        if "=" not in line or cur_set is None:
            continue
        key, value = line.split("=", 1)
        key, value = key.strip(), value.strip()
        if key == "texture":
            plane = dict(texture=value, speed=0.0, vertical=0.0, wind=0.0,
                         vertdelta=0.0, width=0.0, height=0.0, distance=0.0,
                         single=False, noblend=False, color=(255, 255, 255, 255),
                         zastup_up=0, zastup_down=0)
            cur_set.append(plane)
            continue
        if plane is None:
            continue
        if key in ("speed", "vertical", "wind", "vertdelta", "width",
                   "height", "distance"):
            plane[key] = float(value)
        elif key == "single":
            plane["single"] = parse_bool(value)
        elif key == "noblend":
            plane["noblend"] = parse_bool(value)
        elif key == "zastup_up":
            plane["zastup_up"] = int(float(value))
        elif key == "zastup_down":
            plane["zastup_down"] = int(float(value))
        elif key == "color":
            nums = value.strip("{}()").replace(",", " ").split()
            vals = [float(x) for x in nums]
            while len(vals) < 4:
                vals.append(1.0)
            plane["color"] = tuple(max(0, min(255, round(v * 255))) for v in vals[:4])
    return sets


def texture_source(name):
    """levelbacks file for a backgrounds.txt texture name."""
    stem = name.rsplit(".", 1)[0]
    for cand in (f"_a_{stem}.jpg", f"{stem}.jpg", f"_a_{stem}.tga", f"{stem}.tga"):
        p = DATA / "levelbacks" / cand
        if p.is_file():
            return p
    raise SystemExit(f"background texture not found: {name}")


def convert_texture(name, src, dest_dir=OUT):
    dst = dest_dir / f'{name}.4444'
    if not src.name.startswith('_a_'):
        write_texture(src, dst)
        return dst
    w, h, rgba = xbox_pixels(src)
    if w > 512 or h > 512:
        scale = min(512 / w, 512 / h)
        nw = max(8, int(w * scale) // 8 * 8)
        nh = max(8, int(h * scale) // 8 * 8)
        img = Image.frombytes("RGBA", (w, h), rgba).resize((nw, nh), Image.LANCZOS)
        w, h, rgba = nw, nh, img.tobytes()
    else:
        # swizzle_fast needs width_bytes % 16 == 0 and height % 8 == 0
        nw = max(8, w // 8 * 8)
        nh = max(8, h // 8 * 8)
        if (nw, nh) != (w, h):
            img = Image.frombytes("RGBA", (w, h), rgba).resize((nw, nh), Image.LANCZOS)
            w, h, rgba = nw, nh, img.tobytes()
    write_raw4444_swizzled(dst, w, h, rgba)
    return dst


def build_backgrounds(output=OUT, convert=True):
    sets = parse_sets()
    if not sets:
        raise SystemExit("no background sets parsed")
    names = []
    name_index = {}
    for planes in sets:
        for p in planes:
            stem = p["texture"].rsplit(".", 1)[0]
            p["stem"] = stem
            if stem not in name_index:
                name_index[stem] = len(names)
                names.append(stem)
    output.mkdir(parents=True, exist_ok=True)
    for stem in names:
        if convert:
            convert_texture(stem, texture_source(stem), output)
        if not (output / f"{stem}.4444").is_file():
            raise FileNotFoundError(stem)
    bin_path = output / "backgrounds.bin"
    with open(bin_path, "wb") as f:
        f.write(b"SCBG")
        f.write(struct.pack("<HHH", 1, len(sets), len(names)))
        for name in names:
            raw = name.encode("utf-8")
            f.write(struct.pack("<H", len(raw)))
            f.write(raw)
        for planes in sets:
            f.write(struct.pack("<B", len(planes)))
            for p in planes:
                flags = (1 if p["single"] else 0) | (2 if p["noblend"] else 0)
                f.write(struct.pack(
                    "<H7fBB4BHH",
                    name_index[p["stem"]],
                    p["speed"], p["vertical"], p["wind"], p["vertdelta"],
                    p["width"], p["height"], p["distance"],
                    flags, 0,
                    p["color"][0], p["color"][1], p["color"][2], p["color"][3],
                    p["zastup_up"], p["zastup_down"]))
    print(f"backgrounds.bin: {len(sets)} sets, {len(names)} textures, "
          f"{bin_path.stat().st_size} bytes")


if __name__ == "__main__":
    build_backgrounds()
