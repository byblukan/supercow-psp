#!/usr/bin/env python3
"""Repack SuperCow's bitmap font atlas into a compact PSP RGBA4444 texture."""

import argparse
import json
import pathlib
import struct
import subprocess
import tempfile
import zlib

from jpga_convert import write_raw4444_swizzled
from project_paths import data_root

ROOT = pathlib.Path(__file__).resolve().parents[1]
DATA = data_root()
DEFAULT_OUTPUT = ROOT / "assets-psp/font"
CELL_COLUMNS = 22
CELL_ROWS = 22
INK_THRESHOLD = 8
ATLAS_WIDTH = 512
MAX_ATLAS_HEIGHT = 512

# A tiny 3x5 bitmap alphabet for hexadecimal codepoint captions in the preview.
_FONT_3X5 = {
    "0": ("111", "101", "101", "101", "111"),
    "1": ("010", "110", "010", "010", "111"),
    "2": ("111", "001", "111", "100", "111"),
    "3": ("111", "001", "111", "001", "111"),
    "4": ("101", "101", "111", "001", "001"),
    "5": ("111", "100", "111", "001", "111"),
    "6": ("111", "100", "111", "101", "111"),
    "7": ("111", "001", "010", "010", "010"),
    "8": ("111", "101", "111", "101", "111"),
    "9": ("111", "101", "111", "001", "111"),
    "A": ("010", "101", "111", "101", "101"),
    "B": ("110", "101", "110", "101", "110"),
    "C": ("011", "100", "100", "100", "011"),
    "D": ("110", "101", "101", "101", "110"),
    "E": ("111", "100", "110", "100", "111"),
    "F": ("111", "100", "110", "100", "100"),
}


def decode_tga(path):
    """Decode a TGA to row-major RGBA bytes with ffmpeg, as other asset tools do."""
    with tempfile.TemporaryDirectory() as temp_dir:
        output = pathlib.Path(temp_dir) / "font.rgba"
        probe = subprocess.check_output(
            [
                "ffprobe", "-v", "error", "-select_streams", "v:0",
                "-show_entries", "stream=width,height",
                "-of", "csv=s=x:p=0", str(path),
            ],
            text=True,
        ).strip()
        width, height = (int(value) for value in probe.split("x"))
        subprocess.run(
            [
                "ffmpeg", "-v", "error", "-y", "-i", str(path),
                "-f", "rawvideo", "-pix_fmt", "rgba", str(output),
            ],
            check=True,
        )
        rgba = output.read_bytes()
    if len(rgba) != width * height * 4:
        raise ValueError(f"{path}: unexpected decoded byte count")
    return width, height, rgba


def parse_font_table(path):
    data = path.read_bytes()
    if len(data) < 4 or (len(data) - 4) % 4:
        raise ValueError(f"{path}: expected a 4-byte header and 4-byte records")
    declared_width, declared_height = struct.unpack_from("<HH", data)
    records = [
        struct.unpack_from("<HH", data, offset)
        for offset in range(4, len(data), 4)
    ]
    return declared_width, declared_height, records


def alpha_bounds(rgba, image_width, x, y, width, height):
    left, top = width, height
    right = bottom = -1
    for row in range(height):
        source = ((y + row) * image_width + x) * 4 + 3
        for column in range(width):
            if rgba[source + column * 4] > INK_THRESHOLD:
                left = min(left, column)
                top = min(top, row)
                right = max(right, column)
                bottom = max(bottom, row)
    if right < left or bottom < top:
        return None
    return left, top, right + 1, bottom + 1


def crop_rgba(rgba, image_width, x, y, width, height):
    result = bytearray(width * height * 4)
    for row in range(height):
        source = ((y + row) * image_width + x) * 4
        destination = row * width * 4
        result[destination:destination + width * 4] = rgba[
            source:source + width * 4
        ]
    return bytes(result)


def next_power_of_two(value):
    result = 1
    while result < value:
        result *= 2
    return result


def pack_glyphs(glyphs):
    pages = []
    # Keep Russian text, HUD digits and punctuation on the VRAM page.
    # Changing pages forces a draw call even in the middle of a word.
    def pack_order(item):
        cp = item["codepoint"]
        common = cp < 128 or 0x400 <= cp < 0x500 or chr(cp) in "«»…—–№"
        return (not common, -item["h"], -item["w"], cp)

    for glyph in sorted(glyphs, key=pack_order):
        width, height = glyph["w"], glyph["h"]
        if not width or not height:
            glyph["page"] = 0
            glyph["x"] = glyph["y"] = 0
            continue
        placed = False
        for page_index, page in enumerate(pages):
            x, y, row_height = page["x"], page["y"], page["row_height"]
            if x + width > ATLAS_WIDTH:
                x, y = 0, y + row_height
                row_height = 0
            if y + height <= MAX_ATLAS_HEIGHT:
                glyph["page"] = page_index
                glyph["x"], glyph["y"] = x, y
                page["x"] = x + width
                page["y"] = y
                page["row_height"] = max(row_height, height)
                page["used_height"] = max(page["used_height"], y + height)
                placed = True
                break
        if not placed:
            if len(pages) >= 2:
                raise ValueError(
                    "font does not fit in two PSP textures of 512x512"
                )
            page = {"x": 0, "y": 0, "row_height": 0, "used_height": 0}
            page["x"] = width
            page["row_height"] = height
            page["used_height"] = height
            glyph["page"] = len(pages)
            glyph["x"], glyph["y"] = 0, 0
            pages.append(page)
    if not pages:
        pages.append({"used_height": 8})
    for page in pages:
        page["height"] = next_power_of_two(max(8, page["used_height"]))
    return ATLAS_WIDTH, pages


def copy_glyphs_to_atlas(glyphs, atlas_width, atlas_height, page_index):
    atlas = bytearray(atlas_width * atlas_height * 4)
    for glyph in glyphs:
        if (glyph["page"] != page_index or not glyph["w"] or not glyph["h"]):
            continue
        bitmap = glyph.pop("_bitmap")
        for row in range(glyph["h"]):
            source = row * glyph["w"] * 4
            destination = (
                (glyph["y"] + row) * atlas_width + glyph["x"]
            ) * 4
            atlas[destination:destination + glyph["w"] * 4] = bitmap[
                source:source + glyph["w"] * 4
            ]
    return bytes(atlas)


def set_pixel(canvas, width, x, y, color):
    if x < 0 or y < 0 or x >= width:
        return
    offset = (y * width + x) * 4
    canvas[offset:offset + 4] = bytes(color)


def draw_hex_label(canvas, width, x, y, text):
    for character in text:
        pattern = _FONT_3X5[character]
        for row, bits in enumerate(pattern):
            for column, bit in enumerate(bits):
                if bit == "1":
                    set_pixel(canvas, width, x + column, y + row,
                              (145, 220, 170, 255))
        x += 4


def write_png(path, width, height, rgba):
    def chunk(name, content):
        body = name + content
        return (
            struct.pack(">I", len(content)) + body
            + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
        )

    rows = b"".join(
        b"\0" + rgba[row * width * 4:(row + 1) * width * 4]
        for row in range(height)
    )
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(rows, 9))
        + chunk(b"IEND", b"")
    )


def write_preview(path, glyphs):
    columns = 20
    tile_width, tile_height = 48, 48
    rows = (len(glyphs) + columns - 1) // columns
    width, height = columns * tile_width, rows * tile_height
    canvas = bytearray((22, 26, 34, 255) * (width * height))

    for index, glyph in enumerate(glyphs):
        tile_x = (index % columns) * tile_width
        tile_y = (index // columns) * tile_height
        if glyph["w"] and glyph["h"]:
            bitmap = glyph["_bitmap"]
            for py in range(glyph["h"]):
                for px in range(glyph["w"]):
                    alpha = bitmap[(py * glyph["w"] + px) * 4 + 3]
                    if alpha:
                        set_pixel(canvas, width, tile_x + 8 + px,
                                  tile_y + 3 + py, (245, 245, 240, alpha))
        draw_hex_label(
            canvas, width, tile_x + 4, tile_y + 39,
            f"{glyph['codepoint']:04X}",
        )
    write_png(path, width, height, bytes(canvas))


def validate_character_coverage(glyph_by_codepoint):
    required = (
        list(range(ord("A"), ord("Z") + 1))
        + list(range(ord("a"), ord("z") + 1))
        + list(range(ord("0"), ord("9") + 1))
        + [ord(character) for character in '/%-:.!?,+()']
        + list(range(0x0410, 0x0430))
        + list(range(0x0430, 0x0450))
        + [0x0401, 0x0451]
    )
    missing = [codepoint for codepoint in required
               if codepoint not in glyph_by_codepoint]
    if missing:
        raise ValueError(
            "font table is missing required characters: "
            + ", ".join(f"U+{codepoint:04X}" for codepoint in missing)
        )
    blank = [
        codepoint for codepoint in required
        if codepoint != ord(" ")
        and (glyph_by_codepoint[codepoint]["w"] == 0
             or glyph_by_codepoint[codepoint]["h"] < 6)
    ]
    if blank:
        raise ValueError(
            "required characters have no usable bitmap: "
            + ", ".join(f"U+{codepoint:04X}" for codepoint in blank)
        )


def build(output_dir):
    table_path = DATA / "font.dat"
    image_path = DATA / "font.tga"
    declared_width, declared_height, records = parse_font_table(table_path)
    image_width, image_height, source_rgba = decode_tga(image_path)
    if (declared_width, declared_height) != (image_width, image_height):
        raise ValueError(
            f"font.dat declares {declared_width}x{declared_height}, "
            f"but font.tga is {image_width}x{image_height}"
        )
    cell_width = image_width / CELL_COLUMNS
    cell_height = image_height / CELL_ROWS
    glyphs = []
    for record_index, (advance, codepoint) in enumerate(records):
        if not advance or codepoint == 0:
            continue
        # Record zero is a reserved metrics entry; the first atlas cell is the
        # space at record one. The physical atlas therefore has 484 cells for
        # records 1..484; later table rows are metrics for absent glyphs.
        source_cell = record_index - 1
        if source_cell < 0 or source_cell >= CELL_COLUMNS * CELL_ROWS:
            continue

        source_column = source_cell % CELL_COLUMNS
        source_row = source_cell // CELL_COLUMNS
        source_left = round(source_column * cell_width)
        source_top = round(source_row * cell_height)
        source_right = round((source_column + 1) * cell_width)
        source_bottom = round((source_row + 1) * cell_height)
        source_x, source_y = source_left, source_top
        source_cell_width = source_right - source_left
        source_cell_height = source_bottom - source_top
        bounds = alpha_bounds(
            source_rgba, image_width, source_x, source_y,
            source_cell_width, source_cell_height,
        )
        if bounds is None:
            bitmap_width = bitmap_height = bearing_x = bearing_y = 0
            bitmap = b""
        else:
            left, top, right, bottom = bounds
            bitmap_width, bitmap_height = right - left, bottom - top
            # The source raster centers each bitmap in its fixed-width cell.
            # Rebase that cell-centered position to the proportional advance
            # box so narrow glyphs do not inherit fixed-cell padding.
            bearing_x = round(
                left - (source_cell_width - advance) / 2.0
            )
            bearing_y = top
            bitmap = crop_rgba(
                source_rgba, image_width,
                source_x + left, source_y + top,
                bitmap_width, bitmap_height,
            )
        try:
            character = chr(codepoint)
        except ValueError:
            character = ""
        glyphs.append(
            {
                "codepoint": codepoint,
                "character": character,
                "source_cell": source_cell,
                "source_x": source_x,
                "source_y": source_y,
                "x": 0,
                "y": 0,
                "w": bitmap_width,
                "h": bitmap_height,
                "bearing_x": bearing_x,
                "bearing_y": bearing_y,
                "advance": advance,
                "_bitmap": bitmap,
            }
        )

    glyphs.sort(key=lambda glyph: glyph["codepoint"])
    glyph_by_codepoint = {glyph["codepoint"]: glyph for glyph in glyphs}
    validate_character_coverage(glyph_by_codepoint)
    atlas_width, pages = pack_glyphs(glyphs)
    output_dir.mkdir(parents=True, exist_ok=True)
    preview_path = output_dir / "font_preview.png"
    write_preview(preview_path, glyphs)
    for page_index, page in enumerate(pages):
        atlas_height = page["height"]
        atlas_rgba = copy_glyphs_to_atlas(
            glyphs, atlas_width, atlas_height, page_index
        )
        atlas_name = (
            "font_atlas.4444" if page_index == 0
            else f"font_atlas{page_index}.4444"
        )
        write_raw4444_swizzled(
            output_dir / atlas_name, atlas_width, atlas_height, atlas_rgba
        )

    index = {
        "format": "SCPT RGBA4444 swizzled",
        "source": "font.tga + font.dat",
        "source_encoding": "Unicode code points (not Windows-1251/1252)",
        "atlas_width": atlas_width,
        "atlas_height": max(page["height"] for page in pages),
        "atlas_pages": [
            {"page": index, "file": (
                "font_atlas.4444" if index == 0
                else f"font_atlas{index}.4444"
            ), "width": atlas_width, "height": page["height"]}
            for index, page in enumerate(pages)
        ],
        "line_height": round(cell_height),
        "glyph_count": len(glyphs),
        "glyphs": {
            f"U+{glyph['codepoint']:04X}": {
                key: glyph[key]
                for key in (
                    "codepoint", "character", "page", "x", "y", "w", "h",
                    "bearing_x", "bearing_y", "advance",
                )
            }
            for glyph in glyphs
        },
    }
    (output_dir / "font.json").write_text(
        json.dumps(index, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    print(
        f"font: {len(glyphs)} glyphs, {len(pages)} page(s) "
        f"({', '.join(str(atlas_width) + 'x' + str(page['height']) for page in pages)}), "
        f"{output_dir / 'font_atlas.4444'}"
    )
    print(f"preview: {preview_path}")
    print(f"index: {output_dir / 'font.json'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output", type=pathlib.Path, default=DEFAULT_OUTPUT,
        help=f"output directory (default: {DEFAULT_OUTPUT})",
    )
    args = parser.parse_args()
    build(args.output)


if __name__ == "__main__":
    main()
