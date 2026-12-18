"""Shared paths for the asset conversion/build tools.

Original game files are never shipped with this repository.  The PC
installation's `game/data` tree is expected in `game-data/game/data`
(or `SUPERCOW_DATA`): use the Russian 2007 Nevosoft PC release described
in README.md (48 .lev files, txt/ru + audio/voices_ru, JPGA _a_*.jpg).
Demo/trial, English-only repacks and the 2022 Steam re-release are not
validated build inputs.  The extracted Xbox 360 content tree of the 2009
package (584E07D1) is optional (needed for Xbox-only voices/UI textures
and Xbox levels) and is auto-detected under `ref-xbox360/*/Content`
(or `SUPERCOW_XBOX_CONTENT`).
"""
import os
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[1]


def data_root():
    raw = os.environ.get('SUPERCOW_DATA')
    if raw:
        return pathlib.Path(raw).expanduser()
    return ROOT / 'game-data/game/data'


def xbox_content():
    raw = os.environ.get('SUPERCOW_XBOX_CONTENT')
    if raw:
        return pathlib.Path(raw).expanduser()
    base = ROOT / 'ref-xbox360'
    if base.is_dir():
        for candidate in sorted(base.glob('*/Content')):
            if candidate.is_dir():
                return candidate
    return base / '584E07D1/Content'
