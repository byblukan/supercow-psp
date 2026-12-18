"""Extract individual bonus frames before downsampling for PSP."""
import pathlib
import re
import sys
from PIL import Image
from build_sprite_atlas import DATA, ROOT, parse_object_map
from xbox_art import pixels as xbox_pixels
from jpga_convert import write_raw4444_swizzled

SC_GARBAGE_FRAME = 256


def build(dest):
    header = (ROOT / 'port/sc_pickups.h').read_text()
    names = re.findall(r'"(\w+)"', header.split('sc_pickups[] = {')[1].split('};')[0])
    cell = int(re.search(r'#define SC_PICKUP_CELL (\d+)', header)[1])
    atlas = Image.new('RGBA', (512, 512))
    columns = atlas.width // cell
    mapping = parse_object_map(DATA / 'gameobjs.txt')

    def paste(image, slot):
        if slot >= columns * (atlas.height // cell):
            raise ValueError('pickup atlas full')
        frame = image.resize((cell, cell), Image.Resampling.LANCZOS)
        atlas.paste(frame, (slot % columns * cell, slot // columns * cell))

    def load(folder, stem, size):
        w, h, rgba = xbox_pixels(DATA / folder / f'_a_{stem}.jpg')
        if (w, h) != size:
            raise ValueError(f'{stem}: unexpected size {w}x{h}')
        return Image.frombytes('RGBA', size, rgba)

    for index, name in enumerate(names):
        sheet = load('sprites', pathlib.Path(mapping[name]).stem, (512, 256))
        for frame in range(0, 32, 2):
            x, y = frame % 8 * 64, frame // 8 * 64
            paste(sheet.crop((x, y, x + 64, y + 64)), index * 16 + frame // 2)
    for i, fruit in enumerate(('apple', 'plum', 'pear')):
        paste(load('levelobjs', fruit, (64, 64)), len(names) * 16 + i)

    # Storm, fair weather, stone and loose earth, in PSP tile order.
    particles = Image.open(DATA / 'particles.tga').convert('RGBA')
    # Cabbage and retort follow the three fruit cells; CPersBird2's
    # Weapons.AddBullet EGG_BULLID particle (index 35) follows them.
    for i, frame in enumerate((5, 39, 35)):
        x, y = frame % 8 * 64, frame // 8 * 64
        paste(particles.crop((x, y, x+64, y+64)), len(names) * 16 + 3 + i)
    write_raw4444_swizzled(dest, *atlas.size, atlas.tobytes())

    effects = Image.new('RGBA', (128, 128))
    for slot, frame in enumerate((22, 43, 41, 42)):
        x, y = frame % 8 * 64, frame // 8 * 64
        effects.paste(particles.crop((x, y, x+64, y+64)), (slot%2*64, slot//2*64))
    write_raw4444_swizzled(dest.with_name('effects.4444'), *effects.size, effects.tobytes())
    build_garbage(dest.with_name('garbage.4444'))

    # DrawCheckpoint uses three faces for each of the two mushroom types.
    from xbox_art import load as xbox_image
    faces = Image.new('RGBA', (256, 128))
    for variant, stem in enumerate(('checkpoint', 'checkpointEVIL')):
        for frame in range(3):
            src = DATA / 'levelobjs' / f'_a_{stem}0{frame+1}.jpg'
            image = xbox_image(src).resize((40, 80), Image.Resampling.LANCZOS)
            faces.paste(image, ((variant*3 + frame)*42 + 1, 1))
    write_raw4444_swizzled(dest.with_name('checkpoints.4444'), *faces.size, faces.tobytes())


def build_garbage(dest):
    """sprites/garbage.4444 (256x256, see sc_pickups.h).

    Top half: CLevelObj.DrawGarbage's ar_flowers cells (sunflower1 for
    barrel01/subtype 0, romashka1 for bag/1, tomato1 for box/2) resized to
    128x128 squares (the original stretches them to the garbage rect).
    Bottom-right quadrant: particles.tga frames 25,24,16,12 (dust and the
    three petal types used by types 3,7,8,9).
    Top-right quadrant cell (128,0): particles.tga frame 15, the lightning
    impact spark used by CCloudObj.Draw.
    """
    atlas = Image.new('RGBA', (SC_GARBAGE_FRAME, SC_GARBAGE_FRAME), (0, 0, 0, 0))
    for i, stem in enumerate(('sunflower1', 'romashka1', 'tomato1')):
        w, h, rgba = xbox_pixels(DATA / 'levelobjs' / f'_a_{stem}.jpg')
        image = Image.frombytes('RGBA', (w, h), rgba).resize(
            (128, 128), Image.Resampling.LANCZOS)
        atlas.paste(image, ((i & 1) * 128, (i >> 1) * 128))
    particles = Image.open(DATA / 'particles.tga').convert('RGBA')
    for i, frame in enumerate((25, 24, 16, 12)):
        x, y = frame % 8 * 64, frame // 8 * 64
        tile = particles.crop((x, y, x + 64, y + 64))
        atlas.paste(tile, (128 + (i & 1) * 64, 128 + (i >> 1) * 64))
    # Top-right quadrant: particle frame 15 (CCloudObj lightning spark,
    # Particles.AddParticle(light2, ..., num=15)), 64x64 at (128, 0).
    x, y = 15 % 8 * 64, 15 // 8 * 64
    atlas.paste(particles.crop((x, y, x + 64, y + 64)), (128, 0))
    write_raw4444_swizzled(dest, SC_GARBAGE_FRAME, SC_GARBAGE_FRAME,
                           atlas.tobytes())


if __name__ == '__main__':
    build(pathlib.Path(sys.argv[1]))
