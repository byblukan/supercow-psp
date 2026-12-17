#!/usr/bin/env python3
"""Pack the selected level's mapped static objects into small PSP sprite atlases."""
import argparse
import collections
import pathlib
import re
import struct
import sys

from PIL import Image, ImageFilter

from xbox_art import pixels as xbox_pixels
from jpga_convert import write_raw4444_swizzled
from project_paths import data_root

ROOT = pathlib.Path(__file__).resolve().parents[1]
DATA = data_root()
ATLAS_W, ATLAS_H = 512, 512
MAX_PAGES = 2
MAX_SPRITES = 128


def parse_level(path):
    text = path.read_text(errors="replace")
    objects = []
    current = None
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("<obj") and line.endswith("/>"):
            current = {"name": "", "rect": [0.0, 0.0, 0.0, 0.0]}
        elif current is not None and line.startswith("name="):
            current["name"] = line[5:].strip()
        elif current is not None and line.startswith("rect="):
            values = re.findall(r"[-+]?(?:\d+\.?\d*|\.\d+)", line[5:])
            if len(values) >= 4:
                current["rect"] = [float(v) for v in values[:4]]
        elif current is not None and line.startswith("</obj"):
            if current["name"]:
                objects.append(current)
            current = None
    return objects


def parse_object_map(path):
    result = {}
    for raw in path.read_text(errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("[") or line.startswith("//") or "=" not in line:
            continue
        name, texture = line.split("=", 1)
        result[name.strip()] = texture.strip()
    return result


def dedicated_renderer(name):
    return (name == "bridge" or name.startswith("coin") or
            name.startswith("platform") or name.startswith("trampo") or
            name.startswith("dynplatform") or name.startswith("elevator") or
            name in ("ice1", "ice2", "cloud1", "cloud2"))


_SOURCE_CACHE = None


def _get_source_cache():
    global _SOURCE_CACHE
    if _SOURCE_CACHE is None:
        cache = {}
        for subdir in ("levelobjs", "geomobjs", "sprites", "pers", "levelbacks", "characters"):
            folder = DATA / subdir
            if not folder.is_dir():
                continue
            by_name = {}
            for p in folder.iterdir():
                if p.is_file():
                    by_name[p.name.lower()] = p
            cache[subdir] = by_name
        _SOURCE_CACHE = cache
    return _SOURCE_CACHE


def find_source(texture):
    stem = pathlib.Path(texture).stem.lower()
    candidates = ["_a_" + stem + ".jpg", stem + ".jpg", stem + ".tga"]
    cache = _get_source_cache()
    for subdir in ("levelobjs", "geomobjs", "sprites", "pers", "levelbacks", "characters"):
        by_name = cache.get(subdir, {})
        for candidate in candidates:
            path = by_name.get(candidate)
            if path is not None:
                return path
    return None


def contains(outer, inner):
    page, left, top, right, bottom = outer
    p, x, y, r, b = inner
    return page == p and left <= x and top <= y and right >= r and bottom >= b


def improve_layout(items, page_count):
    # Match the actual draw rectangle independently on each axis. A single
    # density for all props avoids abrupt quality changes at tile thresholds.
    for step in range(72, 0, -1):
        density = step / 4
        rectangles = []
        for item in items:
            w, h, _ = item["image"]
            width, height = item["extent"]
            # Dedicated renderers replace these entries with animated frames.
            if item["fallback"]:
                width = height = 0
            tw = min(w, ATLAS_W - 2, max(20, round(width * density)))
            th = min(h, ATLAS_H - 2, max(20, round(height * density)))
            if item["fence"]:
                tw -= tw % 4  # each section must end at a whole texel
            if item["enemy"]:
                # draw_enemies uses the fallback sprite aspect to fit the slot.
                scale = min(tw/w, th/h)
                tw, th = max(1, round(w*scale)), max(1, round(h*scale))
            rectangles.append((tw, th, item))
        if sum((w + 2) * (h + 2) for w, h, _ in rectangles) > page_count * ATLAS_W * ATLAS_H:
            continue
        # Free rectangles may overlap. Split every intersecting rectangle
        # after placement and discard those contained in larger ones.
        free = [(page, 0, 0, ATLAS_W, ATLAS_H) for page in range(page_count)]
        layout = []
        for w, h, item in sorted(rectangles, key=lambda r: -max(r[:2])):
            fits = [(min(r-x-w, b-y-h), page, x, y)
                    for page, x, y, r, b in free if r-x >= w+2 and b-y >= h+2]
            if not fits:
                break
            _, page, x, y = min(fits)
            layout.append((item, page, (x, y), (w, h)))
            right, bottom = x + w + 2, y + h + 2
            remaining = []
            for p, l, t, r, b in free:
                if p != page or r <= x or b <= y or l >= right or t >= bottom:
                    remaining.append((p, l, t, r, b))
                    continue
                if l < x:
                    remaining.append((p, l, t, x, b))
                if t < y:
                    remaining.append((p, l, t, r, y))
                if r > right:
                    remaining.append((p, right, t, r, b))
                if b > bottom:
                    remaining.append((p, l, bottom, r, b))
            free = [rect for rect in set(remaining)
                    if not any(other != rect and contains(other, rect)
                               for other in remaining)]
        else:
            for item, page, slot, dims in layout:
                item.update(page=page, slot=slot, dims=dims)
            return
    raise ValueError("sprite rectangles exceed atlas capacity")


def build_atlas(level, output, extra_levels=(), prefix="levelobj"):
    objects = parse_level(level)
    for extra in extra_levels:
        if extra.is_file():
            objects.extend(parse_level(extra))
    object_map = parse_object_map(DATA / "gameobjs.txt")
    dimensions = collections.defaultdict(lambda: [0.0, 0.0])
    header = (ROOT / 'port/sc_pickups.h').read_text()
    animated = set(re.findall(r'"(\w+)"', header.split('sc_pickups[] = {')[1].split('};')[0]))
    animated.update(('waterfall', 'checkpoint', 'checkpoint2'))
    models = (ROOT / 'port/sc_enemy_models.def').read_text()
    enemies = set(re.findall(r'^SC_MODEL\((\w+),', models, re.M))
    enemy_sources, fence_sources = set(), set()
    static_sources = set()
    name_sources = {}
    missing = collections.Counter()

    for obj in objects:
        name = obj["name"]
        if dedicated_renderer(name):
            continue
        texture = object_map.get(name)
        if not texture or pathlib.Path(texture).name.lower() == "white.jpg":
            continue
        source = find_source(texture)
        if not source:
            missing[name] += 1
            continue
        x0, y0, x1, y1 = obj["rect"]
        width, height = abs(x1-x0), abs(y1-y0)
        key = source.resolve()
        if name in ("fence1", "fence2"):
            # Each span samples one quarter of the sheet.
            width *= 4 / max(1, int(width / 4 + 0.5))
            fence_sources.add(key)
        if name in enemies:
            enemy_sources.add(key)
        name_sources[name] = key
        if name not in animated:
            static_sources.add(key)
            dimensions[key][0] = max(dimensions[key][0], width)
            dimensions[key][1] = max(dimensions[key][1], height)

    if not name_sources:
        raise SystemExit("no mapped sprite assets found for selected level")

    unique_sources = sorted(set(name_sources.values()), key=lambda p: p.name)
    items = []
    for source in unique_sources:
        items.append({"source": source, "extent": dimensions[source],
                      "fence": source in fence_sources, "enemy": source in enemy_sources,
                      "fallback": source not in static_sources, "image": xbox_pixels(source)})
    improve_layout(items, MAX_PAGES)
    page_count = 1 + max(item["page"] for item in items)
    atlas_pixels = [bytearray(ATLAS_W * ATLAS_H * 4) for _ in range(page_count)]
    source_rects = {}
    for item in items:
        source = item["source"]
        width, height, rgba = item["image"]
        out_w, out_h = item["dims"]
        # Pillow filters RGBA in premultiplied alpha to avoid dark outlines.
        image = Image.frombytes("RGBA", (width, height), bytes(rgba))
        frame = image.resize((out_w, out_h), Image.Resampling.LANCZOS)
        if frame.size != image.size:
            # Restore fine contrast lost to resampling without sharpening alpha.
            sharp = frame.convert("RGB").filter(ImageFilter.UnsharpMask(0.9, 55, 4))
            sharp.putalpha(frame.getchannel("A"))
            frame = Image.composite(sharp, frame, frame.getchannel("A"))
        resized = frame.tobytes()
        slot_x, slot_y = item["slot"]
        x, y = slot_x + 1, slot_y + 1
        atlas = atlas_pixels[item["page"]]
        for row in range(out_h):
            src = row * out_w * 4
            dst = ((y + row) * ATLAS_W + x) * 4
            atlas[dst:dst + out_w * 4] = resized[src:src + out_w * 4]
        source_rects[source] = (item["page"], x, y, out_w, out_h)

    output = pathlib.Path(output)
    output.mkdir(parents=True, exist_ok=True)
    for page, pixels in enumerate(atlas_pixels):
        write_raw4444_swizzled(output / f"{prefix}_atlas{page}.4444",
                               ATLAS_W, ATLAS_H, bytes(pixels))
    records = []
    for name in sorted(name_sources):
        page, x, y, w, h = source_rects[name_sources[name]]
        records.append(name.encode("utf-8")[:63].ljust(64, b"\0") +
                       struct.pack("<HHHHH", page, x, y, w, h))
    if len(records) > MAX_SPRITES:
        raise SystemExit(f"sprite index capacity exceeded: {len(records)}")
    index = bytearray(b"SCSI" + struct.pack("<HHHHH", 1, len(records),
                                              ATLAS_W, ATLAS_H, len(atlas_pixels)))
    index.extend(b"".join(records))
    (output / f"{prefix}_atlas.idx").write_bytes(index)
    print(f"atlas: {len(unique_sources)} images, {len(records)} object names, "
          f"{len(atlas_pixels)} page(s), adaptive resolution")
    if missing:
        print("unresolved sprite sources:", ", ".join(f"{name}({count})" for name, count in sorted(missing.items())), file=sys.stderr)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("level", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path, help="output directory for atlas and index")
    parser.add_argument("--extra-level", action="append", default=[], type=pathlib.Path,
                        help="additional level whose objects must also be packed "
                             "(monsters such as snail only appear in later levels)")
    parser.add_argument("--prefix", default="levelobj",
                        help="output filename prefix (default: levelobj -> levelobj_atlas.*)")
    args = parser.parse_args()
    build_atlas(args.level, args.output, args.extra_level, args.prefix)


if __name__ == "__main__":
    main()
