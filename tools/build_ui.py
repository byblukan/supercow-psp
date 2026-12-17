#!/usr/bin/env python3
"""Convert Xbox 360 HUD panels and the animated life icon to PSP textures."""
import argparse
import pathlib

from xbox_art import pixels as xbox_pixels
from jpga_convert import write_raw4444_swizzled
from project_paths import data_root

ROOT = pathlib.Path(__file__).resolve().parents[1]
DATA = data_root()

BARS = [
    ('scorebar', '_a_scorebar.jpg'),
    ('lifebar', '_a_lifebar.jpg'),
    ('levelbar', '_a_levelbar.jpg'),
    ('taskbar', '_a_taskbar.jpg'),
    ('button', '_a_button.jpg'),
    # BUILD 56 fidelity pass: HP fill strip + task icons (SuperCowGame HUD).
    ('lifebar2', '_a_lifebar2.jpg'),
    ('taskicon1', '_a_taskicon1.jpg'),
    ('taskicon2', '_a_taskicon2.jpg'),
    ('taskicon3', '_a_taskicon3.jpg'),
    ('taskicon4', '_a_taskicon4.jpg'),
]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('out_dir', type=pathlib.Path)
    args = parser.parse_args()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    # Xbox CSprite uses 32 frames, eight per row. Resize individually.
    from PIL import Image
    from xbox_art import load
    sheet = load(DATA / 'sprites/_a_life.jpg')
    if sheet.size != (512, 256):
        raise ValueError('unexpected life sheet dimensions')
    heart = Image.new('RGBA', (256, 128))
    for k in range(32):
        x, y = k % 8 * 64, k // 8 * 64
        frame = sheet.crop((x, y, x+64, y+64))
        heart.paste(frame.resize((32,32), Image.Resampling.LANCZOS), (x//2, y//2))
    write_raw4444_swizzled(args.out_dir / 'heart.4444', *heart.size, heart.tobytes())
    for name, filename in BARS:
        src = DATA / 'ui' / filename
        w, h, rgba = xbox_pixels(src)
        if w > 512 or h > 512 or (w & (w - 1)) or (h & (h - 1)):
            raise SystemExit(f'{filename}: {w}x{h} is not a PSP power-of-two texture')
        write_raw4444_swizzled(args.out_dir / f'{name}.4444', w, h, rgba)
        print(f'{args.out_dir / (name + ".4444")} {w} {h}')


if __name__ == '__main__':
    main()
