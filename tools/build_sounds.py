"""Pack the original gameplay clips as mono 44.1 kHz IMA WAV blocks."""
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import sys

from project_paths import data_root, xbox_content

ROOT = Path(__file__).resolve().parents[1]


def pack_sounds(source, dest):
    names = re.findall(r'^SC_SOUND\(\w+, (\w+)\)$',
                       (ROOT / 'port/sc_sounds.def').read_text(), re.M)
    if not names or len(set(names)) != len(names):
        raise ValueError('invalid gameplay sound list')
    names += ["mapopenlevel", "levelcomplete", "ExpSalute1", "ExpSalute2"]
    names += ["praise1", "praise2", "praise3"]
    dest.mkdir(parents=True, exist_ok=True)
    total = 0
    with tempfile.TemporaryDirectory() as work:
        wav = Path(work) / 'effect.wav'
        bank = xbox_content() / 'Audio'
        xbox = names[names.index('dogvoice'):names.index('monsterdeath') + 1]
        xbox += ['killmonster', 'cabbage', 'profretort']
        have_bank = (bank / 'Supercow.xwb').is_file() and (bank / 'Supercow.xsb').is_file()
        if have_bank:
            subprocess.run([sys.executable, ROOT / 'tools/xwb_extract.py',
                            bank / 'Supercow.xwb', bank / 'Supercow.xsb', work, *xbox], check=True)
        else:
            print('Xbox 360 audio bank not found; using PC OGG sounds')
        for name in names:
            if have_bank and name in xbox:
                clip = Path(work) / (name + '.wav')
            else:
                clip = source / (name + '.ogg')
                if not clip.is_file():
                    clip = source / (name + '.wav')
            if not clip.is_file():
                raise FileNotFoundError(f'sound clip missing: {clip}')
            # Trim only the trailing padding, retaining a short natural decay.
            trim = (['-af', 'areverse,silenceremove=start_periods=1:start_duration=0.02:'
                     'start_threshold=-50dB:start_silence=0.4,areverse']
                    if name.startswith('praise') else [])
            subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(clip), *trim,
                            '-ac', '1', '-ar', '44100', '-c:a', 'adpcm_ima_wav',
                            '-block_size', '1024', str(wav)], check=True)
            data = wav.read_bytes()
            chunks = {}
            pos = 12
            while pos + 8 <= len(data):
                tag, size = struct.unpack_from('<4sI', data, pos)
                pos += 8
                chunks[tag] = data[pos:pos + size]
                pos += size + (size & 1)
            fmt = chunks[b'fmt ']
            blocks = chunks[b'data']
            if (struct.unpack_from('<HHI', fmt) != (17, 1, 44100) or
                    struct.unpack_from('<HH', fmt, 12) != (1024, 4) or
                    not blocks or len(blocks) % 1024):
                raise ValueError(f'unsupported IMA format for {name}')
            (dest / (name + '.ima')).write_bytes(blocks)
            total += len(blocks)
    print(f'{len(names)} gameplay sounds, {total} bytes')


if __name__ == '__main__':
    pack_sounds(data_root() / 'audio/sounds',
                ROOT / 'dist/PSP/GAME/SUPERCOW/audio/sounds')
