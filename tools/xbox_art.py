"""Gameplay textures converted to PSP formats from the user's game data.

All inputs are read from the locally supplied original game files
(`game-data/game/data` by default, or `$SUPERCOW_DATA`).  No game art is
included in this repository.
"""
from functools import lru_cache
from pathlib import Path
import struct
import tempfile

from PIL import Image

import jpga_convert
from project_paths import xbox_content

ROOT = Path(__file__).resolve().parents[1]
DATA = xbox_content() / 'data'


@lru_cache(maxsize=256)
def _load_cached(path_str):
    path = Path(path_str)
    suffix = path.suffix.lower()
    if suffix in ('.jpg', '.jpeg'):
        w, h, rgba = jpga_convert.decode_jpga(path)
        return Image.frombytes('RGBA', (w, h), rgba)
    return Image.open(path).convert('RGBA')


def _load_xbox_xnb(src):
    """Optional fallback for assets that only exist in Xbox content."""
    import io
    import xnb_decode as xnb
    folder = xbox_content() / 'data' / src.parent.name
    stem, ext = src.stem, src.suffix[1:]
    candidates = [
        folder / f'{stem}_{ext}.xnb',
        folder / f'{stem}.xnb',
        folder / f'{stem}_{ext.lower()}.xnb',
    ]
    for path in candidates:
        if not path.is_file():
            continue
        stream = io.BytesIO()
        stream.name = src.name
        xnb.texture_to_png(xnb.decompress(str(path)), stream)
        stream.seek(0)
        with Image.open(stream) as image:
            return image.convert('RGBA')
    raise FileNotFoundError(src)


@lru_cache(maxsize=512)
def _load_image(path_str):
    path = Path(path_str)
    if path.is_file():
        return _load_cached(path_str)
    return _load_xbox_xnb(path)


def load(src):
    src = Path(src)
    return _load_image(str(src.resolve()))


def pixels(src):
    im = load(src)
    return im.width, im.height, im.tobytes()


def write_texture(src, dst):
    from jpga_convert import write_raw4444_swizzled, swizzle_fast
    image = load(src)
    if src.name.startswith('_a_ground') and src.name.endswith('.jpg'):
        # A four-unit tile covers 56 PSP pixels. Filter each tile separately
        # to keep neighbouring grass and transparent edge tiles out of it.
        ground = Image.new('RGBA', (256, 256))
        for y in range(4):
            for x in range(4):
                tile = image.crop((x*128, y*128, (x+1)*128, (y+1)*128))
                ground.paste(tile.resize((64, 64), Image.Resampling.LANCZOS),
                             (x*64, y*64))
        image = ground
    w, h = image.size
    if max(w, h) > 512 or min(w, h) < 8 or w & (w - 1) or h & (h - 1):
        raise ValueError(f'{src}: {image.size}')
    dst = Path(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if image.getextrema()[3][0] != 255:
        write_raw4444_swizzled(dst, w, h, image.tobytes())
        return
    rgb = image.convert('RGB').tobytes()
    data = bytearray(w * h * 2)
    for i, (r, g, b) in enumerate(struct.iter_unpack('BBB', rgb)):
        struct.pack_into('<H', data, i * 2,
                         (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11))
    dst.write_bytes(struct.pack('<4sHHI', b'SCPT', w, h, 3) +
                    swizzle_fast(data, w * 2, h))


if __name__ == '__main__':
    import sys
    write_texture(Path(sys.argv[1]), Path(sys.argv[2]))
