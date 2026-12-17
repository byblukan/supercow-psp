#!/usr/bin/env python3
"""Convert the menu, world map and end-screen assets into PSP textures.

Outputs SCPT containers (see port/sc_tex.c) into assets-psp/menu/:
  * <name>.4444  RGBA4444 swizzled (format 2), power-of-two sides <= 512;
  * manifest.json   sizes, used regions (UV) and menutex cell table;
  * map_stages.json world-map stage nodes from gamemap/stages.cfg;
  * menu_strings.json  menu and intro strings (ru/us) decoded from UTF-16.

Textures are sized for the 480x272 screen.  PSP textures must be powers of
two, so 4:3 art is placed in a power-of-two canvas and its UV "used" region is
recorded in the manifest.  Resampling uses ffmpeg (already required by
jpga_convert); the conversion helpers are reused from jpga_convert.
"""
import argparse
import json
import pathlib
import re
import struct
import subprocess
import sys

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

from jpga_convert import decode_jpga, write_png, write_raw4444_swizzled  # noqa: E402
from project_paths import data_root, xbox_content  # noqa: E402

ROOT = TOOLS.parent
DATA = data_root()
XBOX_CONTENT = xbox_content()
OUT_DEFAULT = ROOT / 'assets-psp/menu' 

# name, source (relative to DATA), mode, size
#   native  - keep source size (must be power of two, <= 512)
#   stretch - resample to exact size (power of two)
#   fit     - keep aspect inside a box, place in power-of-two canvas
#   crop    - take the (x, y, w, h) rectangle of the source
TEXTURES = [
    # Main menu (MenuScreen + MainMenu widgets)
    ('menutex', 'ui/_a_menutex.jpg', 'native', None),
    ('menutex_top', 'ui/_a_menutex.jpg', 'crop', (0, 0, 256, 256)),
    ('menu_bg_sky', 'animbacks/sky3.jpg', 'native', None),
    ('menu_bg_water', 'animbacks/water0.jpg', 'native', None),
    ('logo', 'logo.jpg', 'fit', (128, 128)),
    ('button_back', 'ui/_a_button_back.jpg', 'native', None),
    ('button_back_lum', 'ui/_a_button_back_lum.jpg', 'native', None),
    ('arrow', 'ui/_a_arrow.jpg', 'native', None),
    ('compass', 'ui/_a_compass.jpg', 'native', None),
    ('magglass', 'magglass.tga', 'native', None),
    ('tick', 'tick.tga', 'native', None),
    # Level-result icons: the _a_*.jpg sheets are 64x64 animation frames
    # (coin3/diamond01 spin sheets), so take one whole frame each - the
    # old (0,0,32,32) corner crop showed only a quarter of a coin/gem.
    # icon_coin frame (64,64) is the coin face-on with its emblem.
    ('icon_coin', 'sprites/_a_coin3.jpg', 'crop', (64, 64, 64, 64)),
    ('icon_gem', 'sprites/_a_diamond01.jpg', 'crop', (0, 0, 64, 64)),
    # Stats monster row: shell close-up from the snail model texture sheet
    ('icon_monster', 'characters/ulitka.jpg', 'crop', (32, 32, 64, 64)),
    ('map_coin', 'sprites/_a_coin2.jpg', 'crop', (0, 0, 64, 64)),
    ('map_box', 'sprites/_a_aid.jpg', 'crop', (0, 0, 64, 64)),
    # World map (GameMap)
    ('megamap', 'gamemap/megamap.jpg', 'stretch', (512, 512)),
    ('mapback', 'gamemap/mapback.jpg', 'fit', (256, 192)),
    ('mapstart', 'gamemap/mapstart.tga', 'stretch', (128, 64)),
    ('mapstagequestion', 'gamemap/mapstagequestion.tga', 'native', None),
    ('maplevelmark', 'gamemap/maplevelmark.tga', 'native', None),
    ('levelmark', 'gamemap/levelmark.tga', 'native', None),
    ('mapstagemark', 'gamemap/mapstagemark.tga', 'stretch', (64, 64)),
    ('levelglow1', 'gamemap/levelglow1.jpg', 'native', None),
    ('levelglow2', 'gamemap/levelglow2.jpg', 'native', None),
    ('levelglow3', 'gamemap/levelglow3.jpg', 'native', None),
    ('boxglow1', 'gamemap/boxglow1.jpg', 'native', None),
    ('boxglow2', 'gamemap/boxglow2.jpg', 'native', None),
    ('boxglow3', 'gamemap/boxglow3.jpg', 'native', None),
    # Intro comics (StartComicsScreen)
    ('intro_bg', 'levelbacks/backsky1.jpg', 'native', None),
    ('comic1', 'comics/1.jpg', 'stretch', (256, 256)),
    ('comic2', 'comics/2.jpg', 'stretch', (256, 256)),
    ('comic3', 'comics/3.jpg', 'stretch', (256, 256)),
    ('comic4', 'comics/4.jpg', 'stretch', (256, 256)),
    ('comic5', 'comics/5.jpg', 'stretch', (256, 256)),
    # Ending (StageCommics, stage 10)
    ('happyendback', 'happyendback.jpg', 'fit', (256, 192)),
    ('happyend0', 'happyend0.jpg', 'fit', (256, 192)),
    ('happyend1', 'happyend1.jpg', 'fit', (256, 192)),
    # Optional title art, not referenced by the Xbox code (see report)
    # BUILD 56: splash1 stretched to fill the PSP screen (was 'fit' padded
    # canvas, which left a black bar under the art on the splash screen).
    ('splash1', 'splash1.jpg', 'stretch', (512, 288)),
    # BUILD 56: level-loading screen art + trophy room (Xbox LoadingScreen /
    # TrophiesScreeen).  Trophy icons are JPGA (JPEG + raw alpha).
    ('loadscreen', 'loadscreen_jpg.xnb', 'stretch', (512, 256)),
    ('loadbar', 'loadbar_png.xnb', 'stretch', (256, 64)),
    ('trophyback', 'trophyback.jpg', 'stretch', (512, 272)),
    # BUILD 66: diary night picture on the world map (MapArtefacts animscene,
    # Night.jpg frames 0..11 at 150 ms/frame in the original sprite sheet).
    *[(f'night{i}', f'sprites/Night/Night{i:04d}.jpg', 'stretch', (128, 64))
      for i in range(12)],
]

for _i in range(11):
    TEXTURES.append((f'mapstagemark{_i}', f'gamemap/mapstagemark{_i}.tga', 'stretch', (64, 64)))

for _i in range(1, 14):
    TEXTURES.append((f'tr{_i}', f'trophies/_a_tr{_i}.jpg', 'native', None))
    # TrophyRoom draws trN.jpg additively: white-glow outline for owned
    # trophies, blue-tinted pulsing silhouette for locked ones.
    TEXTURES.append((f'trglow{_i}', f'trophies/tr{_i}.jpg', 'native', None))

# BUILD 56: animated menu background (AnimateBack: _a_back0.jpg base +
# scrolling sky/water/waterfalls quads + falling leaves; level0.lev).
TEXTURES += [
    ('animback0', 'animbacks/_a_back0.jpg', 'stretch', (512, 256)),
    ('animsky', 'animbacks/sky3.jpg', 'stretch', (512, 64)),
    ('animwater', 'animbacks/water0.jpg', 'stretch', (512, 64)),
    ('animfall0', 'animbacks/waterfall0.jpg', 'native', None),
    ('animfall1', 'animbacks/waterfall1.jpg', 'native', None),
    ('animfall2', 'animbacks/waterfall2.jpg', 'native', None),
    ('animleaf1', 'animbacks/_a_art_007.jpg', 'fit', (64, 64)),
    ('animleaf2', 'animbacks/_a_art_031.jpg', 'fit', (64, 64)),
    ('animleaf3', 'animbacks/_a_trawa1.jpg', 'native', None),
    ('animleaf4', 'animbacks/_a_trawa2.jpg', 'native', None),
]

# Stage-comic portraits (pers.txt order -> pers/_a_<name>.jpg).  The portraits
# are 512x512 JPGA (JPEG + raw alpha); they are downscaled to 256x256 to keep
# the heap footprint of the stage-comic screen low (see the build report).
# The order here MUST match the order used by build_comics_data() (pers.txt).
PERS_NAMES = [
    'sheep', 'donkey', 'goose', 'han', 'chicken',
    'rabbit', 'cock', 'pig', 'goat', 'bull',
]
for _name in PERS_NAMES:
    TEXTURES.append((f'pers_{_name}', f'pers/_a_{_name}.jpg', 'fit', (256, 256)))

# Textures whose source has no alpha and must be keyed on black (logo.jpg is a
# plain JFIF with an 8BIM metadata tail, not a JPGA alpha tail).
CHROMA_KEY = {'logo'}

MAX_SIDE = 512


def pot(value):
    result = 1
    while result < value:
        result <<= 1
    return result


def ffmpeg_resample(width, height, rgba, new_width, new_height):
    if (width, height) == (new_width, new_height):
        return rgba
    result = subprocess.run([
        'ffmpeg', '-v', 'error', '-f', 'rawvideo', '-pix_fmt', 'rgba',
        '-s', f'{width}x{height}', '-i', 'pipe:0',
        '-vf', f'scale={new_width}:{new_height}:flags=lanczos',
        '-f', 'rawvideo', '-pix_fmt', 'rgba', 'pipe:1',
    ], input=rgba, stdout=subprocess.PIPE, check=True)
    if len(result.stdout) != new_width * new_height * 4:
        raise ValueError(f'resample produced {len(result.stdout)} bytes')
    return result.stdout


def build_texture(mode, size, width, height, rgba):
    """Return (canvas_w, canvas_h, used_w, used_h, rgba)."""
    if mode == 'native':
        if width > MAX_SIDE or height > MAX_SIDE or width & (width - 1) or height & (height - 1):
            raise SystemExit(f'native source {width}x{height} is not a PSP texture size')
        return width, height, width, height, rgba
    if mode == 'crop':
        x, y, crop_w, crop_h = size
        if x + crop_w > width or y + crop_h > height or crop_w & (crop_w - 1) or crop_h & (crop_h - 1):
            raise SystemExit(f'crop {size} does not fit {width}x{height}')
        row = crop_w * 4
        cropped = b''.join(rgba[((y + r) * width + x) * 4:((y + r) * width + x) * 4 + row]
                           for r in range(crop_h))
        return crop_w, crop_h, crop_w, crop_h, cropped
    if mode == 'stretch':
        new_w, new_h = size
        return new_w, new_h, new_w, new_h, ffmpeg_resample(width, height, rgba, new_w, new_h)
    if mode == 'fit':
        box_w, box_h = size
        scale = min(box_w / width, box_h / height)
        new_w = max(1, round(width * scale))
        new_h = max(1, round(height * scale))
        scaled = ffmpeg_resample(width, height, rgba, new_w, new_h)
        canvas_w, canvas_h = pot(box_w), pot(box_h)
        canvas = bytearray(canvas_w * canvas_h * 4)
        row = new_w * 4
        for y in range(new_h):
            dst = y * canvas_w * 4
            canvas[dst:dst + row] = scaled[y * row:(y + 1) * row]
        return canvas_w, canvas_h, new_w, new_h, bytes(canvas)
    raise ValueError(mode)


def chroma_key_black(width, height, rgba, threshold=48, edge=96):
    """Key out the black background of a logo with a soft, feathered edge.

    The original logo.jpg carries no alpha (its post-EOI tail is an 8BIM
    Photoshop resource block, not raw alpha).  A plain luminance key would
    punch holes through dark interior detail (letter bowls, cow spots), so we
    flood-fill the background from the four borders and only make *that*
    region transparent.  The one-pixel ring of foreground pixels touching the
    background gets a luminance ramp so the anti-aliased dark fringe blends
    instead of leaving a black halo.
    """
    lum = [max(rgba[i], rgba[i + 1], rgba[i + 2]) for i in range(0, len(rgba), 4)]
    bg = bytearray(width * height)
    stack = []

    def seed(x, y):
        i = y * width + x
        if not bg[i] and lum[i] < threshold:
            bg[i] = 1
            stack.append((x, y))

    for x in range(width):
        seed(x, 0)
        seed(x, height - 1)
    for y in range(height):
        seed(0, y)
        seed(width - 1, y)
    while stack:
        x, y = stack.pop()
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            nx, ny = x + dx, y + dy
            if 0 <= nx < width and 0 <= ny < height:
                i = ny * width + nx
                if not bg[i] and lum[i] < threshold:
                    bg[i] = 1
                    stack.append((nx, ny))

    out = bytearray(rgba)
    for i in range(width * height):
        out[i * 4 + 3] = 0 if bg[i] else 255

    # Feathered boundary: foreground pixels adjacent to background soften.
    for y in range(height):
        for x in range(width):
            i = y * width + x
            if bg[i]:
                continue
            touches_bg = False
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                nx, ny = x + dx, y + dy
                if 0 <= nx < width and 0 <= ny < height and bg[ny * width + nx]:
                    touches_bg = True
                    break
            if touches_bg and lum[i] < edge:
                a = (lum[i] - threshold) * 255 // max(1, edge - threshold)
                out[i * 4 + 3] = max(0, min(255, a))
    return bytes(out)


# 4x8 grid of 64 px cells in menutex; coordinates match LoadingScreen's
# SetMITexCoord table (id, cell_x, cell_y, cell_w, cell_h).
MENUTEX_CELLS = [
    (0, 0, 0, 1, 1), (1, 1, 0, 1, 1), (2, 0, 1, 1, 1), (3, 1, 1, 1, 1),
    (4, 0, 2, 1, 1), (5, 1, 2, 1, 1), (6, 2, 0, 1, 1), (7, 3, 0, 1, 1),
    (8, 2, 1, 1, 1), (9, 3, 1, 1, 1), (10, 0, 3, 2, 1), (11, 0, 4, 2, 1),
    (12, 2, 3, 1, 2), (13, 3, 3, 1, 2), (14, 0, 7, 1, 1), (15, 1, 7, 1, 1),
    (16, 0, 5, 1, 1), (17, 0, 6, 1, 1), (18, 2, 5, 1, 1), (19, 3, 5, 1, 1),
    (20, 1, 6, 1, 1), (21, 1, 5, 1, 1), (22, 3, 7, 1, 1), (23, 2, 7, 1, 1),
]


def menutex_cells():
    """Cell table for the 4x8 menu texture grid."""
    cells = []
    for cid, x0, y0, sx, sy in MENUTEX_CELLS:
        px = [x0 * 64, y0 * 64, sx * 64, sy * 64]
        cells.append({
            'id': cid,
            'cell': [x0, y0, sx, sy],
            'px': px,
            'uv': [round(px[0] / 256, 6), round(px[1] / 512, 6),
                   round((px[0] + px[2]) / 256, 6), round((px[1] + px[3]) / 512, 6)],
        })
    return cells


def map_stages():
    import struct
    raw = (DATA / 'gamemap/stages.cfg').read_bytes()
    stages = []
    for index in range(len(raw) // 112):
        record = raw[index * 112:(index + 1) * 112]
        pos_x, pos_y = struct.unpack('<2f', record[:8])
        size_x, size_y = struct.unpack('<2f', record[16:24])
        stages.append({
            'stage': index,
            'pos': [round(pos_x, 2), round(pos_y, 2)],
            'size': [round(size_x, 2), round(size_y, 2)],
            'texel_on_megamap_512': [round((pos_x + 512) / 2, 2), round((512 - pos_y) / 2, 2)],
        })
    return stages


def menu_strings():
    result = {}
    for lang in ('ru', 'us'):
        strings = {}
        for name in ('txt/%s/menutext.txt' % lang, 'txt/%s/introcomics.txt' % lang,
                     'txt/%s/strings.txt' % lang, 'txt/%s/tips.txt' % lang):
            text = (DATA / name).read_bytes().decode('utf-16')
            for line in text.splitlines():
                if '=' not in line or line.startswith('['):
                    continue
                key, value = line.split('=', 1)
                strings[key.strip()] = value.strip()
        result[lang] = strings
    return result


def write_scpt(path, width, height, rgba):
    path.parent.mkdir(parents=True, exist_ok=True)
    write_raw4444_swizzled(path, width, height, rgba)
    data = path.read_bytes()
    if data[:4] != b'SCPT' or len(data) != 12 + width * height * 2:
        raise SystemExit(f'{path}: bad SCPT size')


def _read_utf16(rel):
    return (DATA / rel).read_bytes().decode('utf-16')


def pers_names():
    """pers.txt order: name -> tga name. The index is the portrait slot."""
    names = []
    for line in _read_utf16('pers.txt').splitlines():
        line = line.strip()
        if '=' not in line:
            continue
        name, _ = line.split('=', 1)
        names.append(name.strip())
    return names


def comics_script(pers_index):
    """Parse comics.txt (UTF-16) into per-stage lists of lines.

    Each line: dict(kind='hero'|'char', side=0|1, pers=-1.., text=str).
    The original Comics engine supports up to 4 simultaneous portrait slots
    (pers, pers2, pers4, persR, persR2, pers5).  This port renders one
    portrait at a time: every pers* / persL* assignment sets the left portrait,
    every persR* sets the right one, and a v= line is spoken by whichever side
    was assigned last.  `void` means "no portrait".
    """
    stages = [None] * 10
    stage = None
    left = right = None
    active_side = 0

    for raw in _read_utf16('txt/ru/comics.txt').splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.startswith('[') and line.endswith('/]'):
            try:
                stage = int(line[6:-2])
            except ValueError:
                stage = None
            if stage is not None and 0 <= stage < 10:
                stages[stage] = []
                left = right = None
                active_side = 0
            continue
        if line.startswith('[/'):
            stage = None
            continue
        if stage is None or stages[stage] is None:
            continue

        def pers_id(name):
            name = name.strip()
            if name == 'void' or name == '':
                return -1
            return pers_index.get(name, -1)

        m = re.match(r'^persR(\d*)\s*=\s*(.*)$', line)
        if m:
            right = m.group(2).strip()
            active_side = 1
            continue
        m = re.match(r'^persL?(\d*)\s*=\s*(.*)$', line)
        if m:
            left = m.group(2).strip()
            active_side = 0
            continue
        m = re.match(r'^v\s*=\s*(.*)$', line)
        if m:
            text = m.group(1).strip()
            name = right if active_side == 1 else left
            stages[stage].append({'kind': 'char', 'side': active_side,
                                  'pers': pers_id(name), 'text': text})
            continue
        m = re.match(r'^h\s*=\s*(.*)$', line)
        if m:
            text = m.group(1).strip()
            name = right if active_side == 1 else left
            stages[stage].append({'kind': 'hero', 'side': active_side,
                                  'pers': pers_id(name), 'text': text})
            continue
        # hero=, name=, task=, goto=, effect=, sound=, light= are ignored.

    return stages


def build_comics_data(out_path):
    """comics.txt + pers.txt -> compact binary script for the PSP runtime.

    Layout (little endian):
      char[4] magic "SCBC"
      u16 version=1, u16 stage_count, u16 pers_count, u16 reserved
      pers_count x { u8 name_len, u8 name[name_len] }
      stage_count x {
          u16 line_count
          line_count x {
              u8 kind (0=hero, 1=char), u8 side (0=left, 1=right),
              i8 pers (-1 = none), u16 text_len, u8 text[text_len]
          }
      }
    """
    names = pers_names()
    index = {n: i for i, n in enumerate(names)}
    stages = comics_script(index)
    with open(out_path, 'wb') as f:
        f.write(b'SCBC')
        f.write(struct.pack('<4H', 1, len(stages), len(names), 0))
        for name in names:
            raw = name.encode('utf-8')
            f.write(struct.pack('<B', len(raw)))
            f.write(raw)
        for lines in stages:
            entries = lines if lines is not None else []
            f.write(struct.pack('<H', len(entries)))
            for line in entries:
                raw = line['text'].encode('utf-8')
                f.write(struct.pack('<BBbH', 0 if line['kind'] == 'hero' else 1,
                                    line['side'], line['pers'], len(raw)))
                f.write(raw)
    print(f'comics data: {out_path} ({out_path.stat().st_size} bytes, '
          f'{len(stages)} stages, {len(names)} portraits)')


def build_credits_data(out_path):
    """txt/ru/credits.txt -> compact binary slideshow script (CreditsScreen).

    The PC localization file has broken [/item] tags and multi-line names
    (one name per line, separated by blank lines).  Every logical card has
    exactly one `position=` field, so start a new record there and keep
    continuation lines of name/position.

    Layout (little endian):
      char[4] magic "SCCR"
      u16 version=2, u16 record_count
      record_count x {
          i8 pers (-1 = none, else pers_names() index),
          str position, str name, str text   (u16 len + utf8 bytes)
      }
    """
    names = pers_names()
    index = {n: i for i, n in enumerate(names)}
    text = _read_utf16('txt/ru/credits.txt')
    records = []
    cur = None
    field = None
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith('['):
            field = None
            continue
        if '=' in line:
            key, value = line.split('=', 1)
            key, value = key.strip(), value.strip()
            complete = cur is not None and (cur['position'] or cur['name'])
            if cur is None or (key in ('position', 'text', 'persname') and complete):
                cur = dict(position='', name='', text='', pers=-1)
                records.append(cur)
            if key in ('position', 'name', 'text'):
                cur[key] = value
                field = key
            elif key == 'persname':
                cur['pers'] = index.get(value, -1)
                field = None
            else:
                field = None
        elif cur is not None and field in ('position', 'name', 'text'):
            cur[field] += '\n' + line
    with open(out_path, 'wb') as f:
        f.write(b'SCCR')
        f.write(struct.pack('<HH', 2, len(records)))
        for rec in records:
            f.write(struct.pack('<b', rec['pers']))
            for field in (rec['position'], rec['name'], rec['text']):
                raw = field.encode('utf-8')
                f.write(struct.pack('<H', len(raw)))
                f.write(raw)
    print(f'credits data: {out_path} ({out_path.stat().st_size} bytes, '
          f'{len(records)} records)')


def build_diary_data(out_path):
    """txt/ru/diary.txt -> compact binary diary entries (world-map notebook).

    Layout (little endian):
      char[4] magic "SCDB"
      u16 version=1, u16 entry_count (=60, stage-major 10 stages x 6 levels)
      entry_count x { u16 text_len, u8 text[text_len] }  (empty when absent)
    Entry index = (stage-1)*6 + (level-1), matching diary_SS_LL keys.
    """
    text = _read_utf16('txt/ru/diary.txt')
    entries = {}
    cur = None
    for raw_line in text.splitlines():
        line = raw_line.strip()
        m = re.match(r'\[(diary_(\d+)_(\d+))/]', line)
        if m:
            cur = (int(m.group(2)), int(m.group(3)))
            entries[cur] = []
        elif line.startswith('['):
            cur = None
        elif cur is not None:
            entries[cur].append(raw_line.rstrip())
    flat = []
    for stage in range(1, 11):
        for level in range(1, 7):
            lines = entries.get((stage, level), [])
            while lines and not lines[-1].strip():
                lines.pop()
            flat.append('\n'.join(lines))
    with open(out_path, 'wb') as f:
        f.write(b'SCDB')
        f.write(struct.pack('<HH', 1, len(flat)))
        for entry in flat:
            raw = entry.encode('utf-8')
            f.write(struct.pack('<H', len(raw)))
            f.write(raw)
    print(f'diary data: {out_path} ({out_path.stat().st_size} bytes, '
          f'{len(flat)} entries, {sum(1 for e in flat if e)} filled)')


# animbackobjs.txt object name -> PSP menu texture name (TEXTURES above)
ANIMBACK_OBJ_TEX = {
    'sky4': 'animsky', 'water1': 'animwater',
    'waterfalls1': 'animfall0', 'waterfalls2': 'animfall1',
    'waterfalls3': 'animfall2', 'spray1': 'animfall0',
    'leaves1': 'animleaf1', 'leaves2': 'animleaf2',
    'leaves3': 'animleaf3', 'leaves4': 'animleaf4',
}
ANIMBACK_TEX_FILES = {
    'animback0': 'animbacks/_a_back0.jpg',
    'animsky': 'animbacks/sky3.jpg',
    'animwater': 'animbacks/water0.jpg',
    'animfall0': 'animbacks/waterfall0.jpg',
    'animfall1': 'animbacks/waterfall1.jpg',
    'animfall2': 'animbacks/waterfall2.jpg',
    'animleaf1': 'animbacks/_a_art_007.jpg',
    'animleaf2': 'animbacks/_a_art_031.jpg',
    'animleaf3': 'animbacks/_a_trawa1.jpg',
    'animleaf4': 'animbacks/_a_trawa2.jpg',
}


def build_animback_data(out_path):
    """animbacks/level0.lev (CBuffer binary) -> compact SCAB quad list.

    Layout (little endian):
      char[4] magic "SCAB", u16 version=1, u16 tex_count, u16 quad_count
      tex_count x { u8 name_len, u8 name[], u16 design_w, u16 design_h }
      quad_count x { u8 tex_index, u8 type, f32 rect[4], f32 rotation,
                     f32 dtpos[2], u8 flip, i32 laver }
    Types: 0 static, 1 sky, 2 water, 3 waterfall, 4 spray, 5 leaves.
    """
    from PIL import Image
    data = (DATA / 'animbacks/level0.lev').read_bytes()
    off = 0

    def fixed_str(n):
        nonlocal off
        raw = data[off:off + n]
        off += n
        return raw.split(b'\0')[0].decode('ascii', 'replace').strip()

    def i32():
        nonlocal off
        v = struct.unpack_from('<i', data, off)[0]
        off += 4
        return v

    def f32():
        nonlocal off
        v = struct.unpack_from('<f', data, off)[0]
        off += 4
        return v

    level_name = fixed_str(64)
    count = i32()
    quads = []
    for _ in range(count):
        name = fixed_str(32)
        rect = [f32() for _ in range(4)]
        rot = f32()
        dtpos = [f32(), f32()]
        flip = data[off]
        off += 1
        laver = i32()
        quads.append((name, rect, rot, dtpos, flip, laver))

    def tex_type(name):
        if 'sky' in name:
            return 1
        if 'waterfall' in name:
            return 3
        if 'water' in name:
            return 2
        if 'spray' in name:
            return 4
        if 'leaves' in name:
            return 5
        return 0

    tex_names = []
    for qname, *_ in quads:
        tex = ANIMBACK_OBJ_TEX.get(qname)
        if tex and tex not in tex_names:
            tex_names.append(tex)
    with open(out_path, 'wb') as f:
        f.write(b'SCAB')
        f.write(struct.pack('<HHH', 1, len(tex_names), len(quads)))
        for tex in tex_names:
            raw = tex.encode('utf-8')
            with Image.open(DATA / ANIMBACK_TEX_FILES[tex]) as im:
                dw, dh = im.size
            f.write(struct.pack('<B', len(raw)))
            f.write(raw)
            f.write(struct.pack('<HH', dw, dh))
        for name, rect, rot, dtpos, flip, laver in quads:
            tex = ANIMBACK_OBJ_TEX.get(name, tex_names[0] if tex_names else 'animback0')
            f.write(struct.pack('<BB', tex_names.index(tex), tex_type(name)))
            f.write(struct.pack('<4f', *rect))
            f.write(struct.pack('<f', rot))
            f.write(struct.pack('<2f', *dtpos))
            f.write(struct.pack('<Bi', flip, laver))
    print(f'animback data: {out_path} ({out_path.stat().st_size} bytes, '
          f'"{level_name}", {len(quads)} quads, {len(tex_names)} textures)')


def _xbox_texture(source):
    """Decode textures/<source> XNB from the local Xbox 360 content tree."""
    from io import BytesIO
    from PIL import Image
    from xnb_decode import decompress, texture_to_png
    path = XBOX_CONTENT / 'data' / source
    stream = BytesIO()
    stream.name = 'texture.png'
    texture_to_png(decompress(str(path)), stream)
    stream.seek(0)
    with Image.open(stream) as image:
        return image.width, image.height, image.convert('RGBA').tobytes()


# PC fallbacks when Xbox content is not supplied: loadscreen/loadbar exist
# in the PC game data under their normal .jpg names.
XNB_PC_FALLBACK = {
    'loadscreen_jpg.xnb': 'loadscreen.jpg',
    'loadbar_png.xnb': 'loadbar.jpg',
}


def resolve_menu_source(source):
    if source.endswith('.xnb'):
        if (XBOX_CONTENT / 'data' / source).is_file():
            return 'xnb', source
        fallback = XNB_PC_FALLBACK.get(source)
        if fallback and (DATA / fallback).is_file():
            return 'file', fallback
        return None, None
    if (DATA / source).is_file():
        return 'file', source
    return None, None


def menu_source(source):
    kind, resolved = resolve_menu_source(source)
    if kind == 'file':
        return decode_jpga(DATA / resolved)
    return _xbox_texture(resolved)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('out_dir', type=pathlib.Path, nargs='?', default=OUT_DEFAULT)
    parser.add_argument('--preview', type=pathlib.Path,
                        help='also write PNG previews of every converted texture here')
    args = parser.parse_args()
    out = args.out_dir
    out.mkdir(parents=True, exist_ok=True)

    manifest = {'screen': 480, 'height': 272, 'textures': {}}
    total = 0
    groups = {}
    for name, source, mode, size in TEXTURES:
        kind, resolved = resolve_menu_source(source)
        if kind is None:
            print(f'skip {name}: missing {source}')
            continue
        width, height, rgba = menu_source(source)
        if name in CHROMA_KEY:
            rgba = chroma_key_black(width, height, rgba)
        cw, ch, uw, uh, data = build_texture(mode, size, width, height, rgba)
        dst = out / f'{name}.4444'
        write_scpt(dst, cw, ch, data)
        if args.preview:
            args.preview.mkdir(parents=True, exist_ok=True)
            write_png(args.preview / f'{name}.png', cw, ch, data)
        nbytes = dst.stat().st_size
        total += nbytes
        group = name.rstrip('0123456789') if name.startswith(('comic', 'mapstagemark', 'levelglow', 'boxglow')) else name
        groups[group] = groups.get(group, 0) + nbytes
        manifest['textures'][name] = {
            'file': dst.name, 'source': source, 'mode': mode,
            'w': cw, 'h': ch, 'used_w': uw, 'used_h': uh,
            'uv': [round(uw / cw, 6), round(uh / ch, 6)], 'bytes': nbytes,
        }
        print(f'{dst.name:24s} {cw}x{ch} used {uw}x{uh} {nbytes} B  <- {source}')

    # Xbox-only UI textures, generated when the user supplied the Xbox 360
    # content tree.  They are optional: PC-only builds skip them with a note.
    from PIL import Image as _PILImage
    xbox_extras = [
        ('hud', 'gamemap/hud_jpg.xnb', (256, 512), _PILImage.Resampling.LANCZOS),
        ('splash2', 'splash2_png.xnb', (512, 288), _PILImage.Resampling.LANCZOS),
        ('mapframe', 'gamemap/sdtv_frame_png.xnb', (512, 512), _PILImage.Resampling.BICUBIC),
    ]
    for name, source, size, resample in xbox_extras:
        xnb_path = XBOX_CONTENT / 'data' / source
        if not xnb_path.is_file():
            print(f'skip Xbox texture {name}: missing {xnb_path}')
            continue
        width, height, rgba = _xbox_texture(source)
        img = _PILImage.frombytes('RGBA', (width, height), rgba).resize(size, resample)
        dst = out / f'{name}.4444'
        write_raw4444_swizzled(dst, size[0], size[1], img.tobytes())
        nbytes = dst.stat().st_size
        total += nbytes
        manifest['textures'][name] = {
            'file': dst.name, 'source': source, 'mode': 'resize',
            'w': size[0], 'h': size[1], 'used_w': size[0], 'used_h': size[1],
            'uv': [1.0, 1.0], 'bytes': nbytes,
        }
        print(f'{dst.name:24s} {size[0]}x{size[1]} {nbytes} B  <- {source} (Xbox)')

    manifest['menutex_cells'] = menutex_cells()
    manifest['map_stages'] = map_stages()
    manifest['total_bytes'] = total
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=1, ensure_ascii=False), encoding='utf-8')
    (out / 'menu_strings.json').write_text(
        json.dumps(menu_strings(), indent=1, ensure_ascii=False), encoding='utf-8')
    build_comics_data(out / 'comics.bin')
    build_diary_data(out / 'diary.bin')
    build_credits_data(out / 'credits.bin')
    build_animback_data(out / 'animback.bin')
    print(f'total {total} B in {len(manifest["textures"])} textures')
    for group, nbytes in sorted(groups.items()):
        print(f'  group {group:18s} {nbytes} B')


if __name__ == '__main__':
    main()
