#!/usr/bin/env python3
import argparse
from build_sounds import pack_sounds
from build_backgrounds import build_backgrounds
from project_paths import data_root, xbox_content
from build_sprite_atlas import build_atlas as build_sprite_atlas
import concurrent.futures
import json
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
port = root / 'port'
dist = root / 'dist'


def run(argv, cwd=None, env=None):
    subprocess.run(argv, cwd=cwd or root, env=env, check=True)


def pack_praise(audio_source, sounds_out):
    # The streaming voice reader expects mono Vorbis.
    for i in range(1, 4):
        name = f'praise{i}.ogg'
        run(['ffmpeg', '-loglevel', 'error', '-y', '-i', str(audio_source / 'sounds' / name),
             '-ac', '1', '-ar', '44100', '-c:a', 'libvorbis', '-q:a', '5', str(sounds_out / name)])


def build_font_index(font_json, out_path):
    """font.json -> compact binary glyph index for the PSP runtime.

    Layout (little endian):
      char[4] magic "SCFN"
      u16 version=1, u16 line_height, u16 page_count, u16 reserved
      page_count x { u16 width, u16 height }
      u32 glyph_count
      glyph_count x 20 bytes:
          u16 codepoint, u16 x, y, w, h, s16 bearing_x, bearing_y,
          u16 advance, u8 page, u8 reserved[3]
    """
    data = json.loads(font_json.read_text(encoding='utf-8'))
    pages = data['atlas_pages']
    glyphs = data['glyphs']
    with open(out_path, 'wb') as f:
        f.write(b'SCFN')
        f.write(struct.pack('<4H', 1, int(data['line_height']), len(pages), 0))
        for page in pages:
            f.write(struct.pack('<2H', int(page['width']), int(page['height'])))
        f.write(struct.pack('<I', len(glyphs)))
        for key in sorted(glyphs, key=lambda k: glyphs[k]['codepoint']):
            g = glyphs[key]
            f.write(struct.pack('<HhhhhhhHBxxx',
                                g['codepoint'], g['x'], g['y'], g['w'], g['h'],
                                g['bearing_x'], g['bearing_y'], g['advance'],
                                g['page']))
    print(f'font index: {out_path} ({out_path.stat().st_size} bytes, '
          f'{len(glyphs)} glyphs, {len(pages)} pages)')


# Menu strings shipped to the PSP runtime, in the exact order of the
# SC_STR_* enum in port/main.c.
MENU_STRINGS = [
    'main', 'new game', 'trophy', 'info', 'exit',
    'introduction', 'hiscore', 'credits', 'back',
    'stage', 'level', 'start', 'levelnumber',
    'tasktitle', 'task1', 'task2', 'task3', 'task4', 'task5', 'task6',
    'donetask1', 'donetask2', 'donetask3', 'donetask4', 'donetask5',
    'donetask6', 'openexit', 'bossfight',
    'stats', 'yourscore', 'coinstat', 'gemstat', 'monsterstat', 'secretstat',
    'completeness',
    'gameover', 'dontbesad', 'loselastlife',
    'loselife', 'onemorelife', 'lastlife',
    'continue', 'introname',
    'introcomics1', 'introcomics2', 'introcomics3', 'introcomics4', 'introcomics5',
    'runkey', 'jumpkey', 'levelcomplete', 'menu', 'restart level',
    # BUILD 56: settings sliders, pause options, trophy room texts.
    'sfxvolume', 'musicvolume', 'options', 'resume game', 'pressanykey',
    'mainatgame', 'newtrophy', 'congrat', 'youhavegot',
    'willgettrophy', 'havegottrophy',
    *('trophyname%d' % i for i in range(1, 14)),
    *('trophysubname%d' % i for i in range(1, 14)),
    *('trophytip%d' % i for i in range(1, 14)),
]


def build_menu_data(manifest_path, strings_path, out_path):
    """manifest.json + menu_strings.json -> compact binary for the PSP runtime.

    Layout (little endian):
      char[4] magic "SCMB"
      u16 version=1, u16 string_count, u16 stage_count, u16 reserved
      stage_count x { f32 pos_x, f32 pos_y }   (stages.cfg `pos`, per manifest)
      string_count x { u16 byte_len, u8 utf8_bytes[byte_len] }
    """
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    strings = json.loads(strings_path.read_text(encoding='utf-8'))['ru']
    stages = manifest['map_stages']
    missing = [k for k in MENU_STRINGS if k not in strings]
    if missing:
        raise SystemExit(f'menu_strings.json is missing keys: {missing}')
    with open(out_path, 'wb') as f:
        f.write(b'SCMB')
        f.write(struct.pack('<4H', 1, len(MENU_STRINGS), len(stages), 0))
        for stage in stages:
            x, y = stage['pos']
            f.write(struct.pack('<2f', float(x), float(y)))
        for key in MENU_STRINGS:
            raw = strings[key].encode('utf-8')
            f.write(struct.pack('<H', len(raw)))
            f.write(raw)
    print(f'menu data: {out_path} ({out_path.stat().st_size} bytes, '
          f'{len(MENU_STRINGS)} strings, {len(stages)} map stages)')


parser = argparse.ArgumentParser(description='Build and package Supercow PSP')
parser.add_argument('--build-num', default='1')
parser.add_argument('--stage', default='1')
parser.add_argument('--level', default='level01.lev')
parser.add_argument('--replace-dist', action='store_true',
                    help='replace an existing dist directory after the new package succeeds')
parser.add_argument('--pc-levels', action='store_true',
                    help='use the PC .lev files instead of the Xbox-converted '
                         'levels in the extracted Xbox 360 content (tools/xnb_decode.py)')
args = parser.parse_args()

# Original game files are supplied locally by the user (never committed):
#   game-data/game/data      (PC installation data; or $SUPERCOW_DATA)
#   ref-xbox360/*/Content    (optional extracted Xbox 360 content;
#                             or $SUPERCOW_XBOX_CONTENT)
data_root_path = data_root()
xbox_root = xbox_content()
if not (data_root_path / 'levels').is_dir():
    raise SystemExit(
        'Original PC game data not found at '
        f'{data_root_path}.\n'
        'Copy the installed game\'s game/data directory to '
        'game-data/game/data, or set SUPERCOW_DATA to its path.')
if not (data_root_path / 'levelobjs').is_dir():
    raise SystemExit(f'incomplete game data tree: {data_root_path}')

# Levels come from the Xbox 360 build when the extracted XNB files are
# available (converted into a temporary cache by tools/xnb_decode.py),
# otherwise from the PC .lev files.  The Xbox conversion is verified
# against the PC twins cell-by-cell.
levels_source_root = data_root_path / 'levels'
levels_tmp = None
if not args.pc_levels:
    xbox_levels = xbox_root / 'data/levels'
    if xbox_levels.is_dir() and any(xbox_levels.glob('*/*_lev.xnb')):
        levels_tmp = tempfile.TemporaryDirectory(prefix='.supercow-levels-', dir=root)
        converted = pathlib.Path(levels_tmp.name)
        cmd = ['python3', str(root / 'tools/xnb_decode.py'), 'levels',
               str(xbox_levels), str(converted), '--pc', str(data_root_path / 'levels')]
        try:
            run(cmd)
            levels_source_root = converted
            print(f'levels source: Xbox 360 XNB converted ({xbox_levels})')
        except subprocess.CalledProcessError:
            print('warning: Xbox level conversion failed; using PC .lev files')
            levels_source_root = data_root_path / 'levels'
    else:
        print(f'levels source: PC .lev files ({levels_source_root})')
else:
    print(f'levels source: PC .lev files ({levels_source_root})')

stage_dir = levels_source_root / args.stage
selected_level = stage_dir / args.level
if not selected_level.is_file() and levels_source_root != data_root_path / 'levels':
    print(f'warning: {selected_level} missing from Xbox levels; using PC levels')
    levels_source_root = data_root_path / 'levels'
    stage_dir = levels_source_root / args.stage
    selected_level = stage_dir / args.level
if not selected_level.is_file():
    raise SystemExit(f'level not found: {selected_level}')
if dist.exists() and not args.replace_dist:
    raise SystemExit(f'{dist} already exists; pass --replace-dist to replace it after a successful build')

env = os.environ.copy()
pspdev = env.get('PSPDEV', str(pathlib.Path.home() / 'pspdev'))
env['PSPDEV'] = pspdev
env['PATH'] = str(pathlib.Path(pspdev) / 'bin') + os.pathsep + env.get('PATH', '')
# SC_PROFILE=1 (rebuild.sh DEBUG=1) turns the on-device phase profiler on;
# the package stays a release build by default.
run(['python3', str(root / 'tools/build_tips.py'), str(port / 'sc_tips_data.h')])
run(['make', '-B', f'BUILD_NUM={args.build_num}',
     f'START_STAGE={args.stage}', f'START_LEVEL={args.level}',
     f'PROFILE={env.get("SC_PROFILE", "0")}'], port, env=env)
# Keep the unstripped ELF of exactly this build for psp-addr2line / psp-gdb
# symbolication on the PC (the EBOOT.PBP is stripped). hw-logs/build<N>/.
elf_archive = root / 'hw-logs' / f'build{args.build_num}'
elf_archive.mkdir(parents=True, exist_ok=True)
shutil.copy2(port / 'supercow-psp.elf', elf_archive / 'supercow-psp.elf')

# Build the complete package away from dist. A failed conversion leaves the current package untouched.
with tempfile.TemporaryDirectory(prefix='.supercow-dist-', dir=root) as temp_dir:
    staged_dist = pathlib.Path(temp_dir) / 'dist'
    out = staged_dist / 'PSP/GAME/SUPERCOW'
    (out / 'levelobjs').mkdir(parents=True)
    shutil.copy2(port / 'EBOOT.PBP', out / 'EBOOT.PBP')

    levels_out = out / 'levels'
    for source_stage in sorted(levels_source_root.iterdir()):
        if not source_stage.is_dir():
            continue
        stage_out = levels_out / source_stage.name
        stage_out.mkdir(parents=True, exist_ok=True)
        for level_source in sorted(source_stage.glob('*.lev')):
            shutil.copy2(level_source, stage_out / level_source.name)

    for i in range(1, 6):
        source = data_root_path / 'levelobjs' / f'_a_ground{i}.jpg'
        destination = out / 'levelobjs' / f'_a_ground{i}.4444'
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(source), str(destination)])

    for i in range(1, 11):
        source = data_root_path / 'levelobjs' / f'_a_platform{i}.jpg'
        if source.is_file():
            run(['python3', str(root / 'tools/xbox_art.py'),
                 str(source), str(out / 'levelobjs' / f'platform{i}.4444')])
    for i in range(1, 5):
        source = data_root_path / 'levelobjs' / f'_a_dynplatform{i}.jpg'
        if source.is_file():
            run(['python3', str(root / 'tools/xbox_art.py'),
                 str(source), str(out / 'levelobjs' / f'dynplatform{i}.4444')])
    for i in range(1, 3):
        source = data_root_path / 'levelobjs' / f'_a_elevator{i}.jpg'
        if source.is_file():
            run(['python3', str(root / 'tools/xbox_art.py'),
                 str(source), str(out / 'levelobjs' / f'elevator{i}.4444')])

    for i in range(2):
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(data_root_path / 'levelobjs' / f'_a_bridge{i}.jpg'),
             str(out / 'levelobjs' / f'bridge{i}.4444')])

    for i in range(1, 5):
        source_name = '_a_trampoline.jpg' if i == 1 else f'_a_trampoline{i}.jpg'
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(data_root_path / 'levelobjs' / source_name),
             str(out / 'levelobjs' / f'trampoline{i}.4444')])
    for i in range(1, 5):
        source_name = '_a_trampopressed.jpg' if i == 1 else f'_a_trampopressed{i}.jpg'
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(data_root_path / 'levelobjs' / source_name),
             str(out / 'levelobjs' / f'trampopressed{i}.4444')])

    for stem in ('waterfall', 'waterfall2', 'waterup'):
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(data_root_path / 'levelobjs' / f'_a_{stem}.jpg'),
             str(out / 'levelobjs' / f'{stem}.4444')])

    # Power-up HUD icons (jump / hypershoes / firmness), 64x64 JPGA.
    for icon_name in ('jump', 'horseshoe', 'firmness'):
        src_icon = data_root_path / 'levelobjs' / f'_a_{icon_name}.jpg'
        if src_icon.is_file():
            run(['python3', str(root / 'tools/xbox_art.py'), str(src_icon),
                 str(out / 'levelobjs' / f'{icon_name}.4444')])

    sprites_source = data_root_path / 'sprites'
    sprites_out = out / 'sprites'
    sprites_out.mkdir(parents=True, exist_ok=True)
    for i in range(1, 4):
        run(['python3', str(root / 'tools/xbox_art.py'),
             str(sprites_source / f'_a_coin{i}.jpg'),
             str(sprites_out / f'coin{i}.4444')])
    run(['python3', str(root / 'tools/build_pickups.py'), str(sprites_out / 'pickups.4444')])
    extra_levels = [p for p in sorted(stage_dir.glob('*.lev'))
                    if p.name != args.level]
    # Build in-process so decoded source textures are reused from memory
    # across all 48 per-level atlases (subprocesses would re-decode each
    # image 48 times).
    build_sprite_atlas(selected_level, sprites_out, extra_levels, 'levelobj')
    for source_stage in sorted(levels_source_root.iterdir()):
        if not source_stage.is_dir():
            continue
        for level_source in sorted(source_stage.glob('*.lev')):
            prefix = f's{source_stage.name}_{level_source.stem}'
            build_sprite_atlas(level_source, sprites_out, (), prefix)

    characters_source = data_root_path / 'characters'
    characters_out = out / 'characters'
    characters_out.mkdir(parents=True, exist_ok=True)
    for name in ['cow.chr', 'cow.skl', *sorted(p.name for p in characters_source.glob('cow_*.anm'))]:
        shutil.copy2(characters_source / name, characters_out / name)
    run(['python3', str(root / 'tools/build_enemies.py'), str(characters_out)], env=env)
    run(['python3', str(root / 'tools/xbox_art.py'),
         str(characters_source / 'korova.jpg'), str(characters_out / 'korova.4444')], env=env)
    # Menu banjo prop (geomobjs/banjo.cgo: mesh + texture).
    geomobjs_source = data_root_path / 'geomobjs'
    shutil.copy2(geomobjs_source / 'banjo.msh', characters_out / 'banjo.msh')
    run(['python3', str(root / 'tools/xbox_art.py'),
         str(geomobjs_source / 'banjo_tex.jpg'),
         str(characters_out / 'banjo.4444')], env=env)

    # Faithful level backgrounds (backgrounds.txt -> SCBG bin + textures).
    backgrounds_out = out / 'levelbacks'
    backgrounds_out.mkdir(parents=True, exist_ok=True)
    build_backgrounds(backgrounds_out, convert=True)

    # Original HUD panels (score / health / level / task / button).
    run(['python3', str(root / 'tools/build_ui.py'), str(out / 'ui')])

    # Proportional bitmap font (2 SCPT pages + binary glyph index).
    font_out = out / 'font'
    font_out.mkdir(parents=True, exist_ok=True)
    run(['python3', str(root / 'tools/build_font.py'), '--output', str(font_out)])
    (font_out / 'font_preview.png').unlink(missing_ok=True)
    build_font_index(font_out / 'font.json', font_out / 'font.bin')

    # Menu / world-map / comics textures + binary menu data.
    menu_out = out / 'menu'
    menu_out.mkdir(parents=True, exist_ok=True)
    run(['python3', str(root / 'tools/build_menu_assets.py'), str(menu_out)])
    build_menu_data(menu_out / 'manifest.json', menu_out / 'menu_strings.json',
                    menu_out / 'menu.bin')

    audio_source = data_root_path / 'audio'
    music_out = out / 'audio/music'
    sounds_out = out / 'audio/sounds'
    music_out.mkdir(parents=True, exist_ok=True)
    sounds_out.mkdir(parents=True, exist_ok=True)
    for track in sorted((audio_source / 'music').glob('*.ogg')):
        shutil.copy2(track, music_out / track.name)
    for sfx_name in [
        # BUILD 55: screen SFX (menu clicks, stats rows, ending flash)
        'menu.ogg', 'stats0.ogg', 'stats1.ogg', 'stats2.ogg',
        'stats3.ogg', 'stats4.ogg', 'stats5.ogg', 'camera.ogg',
        # BUILD 56: level-complete / map-open stings, stats salute
        'levelcomplete.ogg', 'mapopenlevel.ogg',
        'ExpSalute1.ogg', 'ExpSalute2.ogg',
    ]:
        shutil.copy2(audio_source / 'sounds' / sfx_name, sounds_out / sfx_name)

    pack_sounds(audio_source / "sounds", sounds_out)
    pack_praise(audio_source, sounds_out)

    # Xbox-only intro-comic voices (XMA2 decoded from the XWB bank).
    xbox_bank = xbox_root / 'Audio'
    if (xbox_bank / 'Supercow.xwb').is_file() and (xbox_bank / 'Supercow.xsb').is_file():
        with tempfile.TemporaryDirectory(prefix='.supercow-xwb-', dir=root) as xwb_out:
            run(['python3', str(root / 'tools/xwb_extract.py'),
                 str(xbox_bank / 'Supercow.xwb'), str(xbox_bank / 'Supercow.xsb'),
                 str(xwb_out)])
            for n in range(1, 6):
                voice = pathlib.Path(xwb_out) / f'intro{n}.ogg'
                if voice.is_file():
                    shutil.copy2(voice, sounds_out / voice.name)
                else:
                    print(f'warning: intro voice missing after XWB extract: {voice.name}')
    else:
        print('warning: Xbox 360 audio bank not found; intro voices skipped (PC-only build)')

    # BUILD 56: stage-comic voices (PC voices_ru, played per comic line).
    voices_source = audio_source / 'voices_ru'
    if voices_source.is_dir():
        voices_out = out / 'audio/voices'
        voices_out.mkdir(parents=True, exist_ok=True)
        for voice in sorted(voices_source.glob('*.ogg')):
            shutil.copy2(voice, voices_out / voice.name)

    backup = pathlib.Path(temp_dir) / 'previous-dist'
    if dist.exists():
        os.replace(dist, backup)
    try:
        os.replace(staged_dist, dist)
    except BaseException:
        if backup.exists() and not dist.exists():
            os.replace(backup, dist)
        raise

print(f'Built {dist / "PSP/GAME/SUPERCOW"}')
