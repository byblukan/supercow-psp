"""Pack only enemy skeletons, textures and clips referenced by the renderer."""
from pathlib import Path
import shutil
import subprocess
import sys

from project_paths import data_root

ROOT = Path(__file__).resolve().parents[1]
SOURCE = data_root() / 'characters' 


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    converted = set()
    for line in (ROOT / 'port/sc_enemy_models.def').read_text().splitlines():
        if not line.startswith('SC_MODEL('):
            continue
        name, manifest, *clips = (s.strip() for s in line[9:-1].split(','))
        if len(clips) != 4 or clips[0] == 'none':
            raise ValueError(line)
        if manifest not in converted:
            data = (SOURCE / (manifest + '.chr')).read_bytes()
            skeleton, texture = (data[i:i+32].split(b'\0')[0].decode('ascii') for i in (0, 32))
            shutil.copy2(SOURCE / skeleton, out / (manifest + '.skl'))
            subprocess.run([sys.executable, str(ROOT / 'tools/xbox_art.py'),
                            str(SOURCE / texture), str(out / (manifest + '_tex.4444'))],
                           check=True)
            converted.add(manifest)
        for clip in clips:
            if clip != 'none':
                shutil.copy2(SOURCE / (clip + '.anm'), out / (clip + '.anm'))


if __name__ == '__main__':
    build(Path(sys.argv[1]))
