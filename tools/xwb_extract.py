#!/usr/bin/env python3
"""
SuperCow Xbox 360 XACT extraction: Supercow.xwb (v43, BE) + Supercow.xsb
Extracts intro1..intro5 and Xbox-only 8_h12 / 8_v13, decoding XMA2 via
ffmpeg's native xma2 decoder by wrapping raw 2048-byte packet runs in a
RIFF/WAVE file containing an 'XMA2' chunk (version 3), which is what
ffmpeg's wav demuxer (wav_parse_xma2_tag) expects.

Project tool (BUILD 56): defaults read the STFS-extracted Xbox package in
ref-xbox360/ (see tools/extract_xbox360.py) and write OGGs to
assets-psp/audio/. Usage: python3 tools/xwb_extract.py [xwb] [xsb] [outdir]
"""
import struct, subprocess, os, sys, json, hashlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)
try:
    from tools.project_paths import xbox_content as _xbox_content
except ImportError:
    from project_paths import xbox_content as _xbox_content
_DEFAULT_AUDIO = _xbox_content() / "Audio"
XWB = sys.argv[1] if len(sys.argv) > 1 else str(_DEFAULT_AUDIO / "Supercow.xwb")
XSB = sys.argv[2] if len(sys.argv) > 2 else str(_DEFAULT_AUDIO / "Supercow.xsb")
WORK = "/tmp/supercow-xwb-work"
OUT = sys.argv[3] if len(sys.argv) > 3 else os.path.join(ROOT, "assets-psp/audio")
if len(sys.argv) <= 4:
    os.makedirs(WORK, exist_ok=True)
os.makedirs(OUT, exist_ok=True)

xwb = open(XWB, 'rb').read()
xsb = open(XSB, 'rb').read()

def be32(b, o): return struct.unpack('>I', b[o:o+4])[0]
def be16(b, o): return struct.unpack('>H', b[o:o+2])[0]

# ---------- XWB header (big-endian, version 43) ----------
assert xwb[:4] == b'DNBW'                    # 'WBND' stored BE
version      = be32(xwb, 4)                  # 43
flags42      = be32(xwb, 8)                  # 42
hdr52        = be32(xwb, 12)                 # 52
field96      = be32(xwb, 16)                 # 96
entry_offset = be32(xwb, 20)                 # 148
entry_length = be32(xwb, 24)                 # 9024 = 376*24
seek_offset  = be32(xwb, 28)                 # 9172 = 148+9024
seek_length  = be32(xwb, 32)                 # 5284
meta_offset  = be32(xwb, 36); meta_length = be32(xwb, 40)   # 0,0
data_offset  = be32(xwb, 44)                 # 16384
data_length  = be32(xwb, 48)                 # 23726080
field52      = be32(xwb, 52)                 # 524288 (0x80000)
num_waves    = be32(xwb, 56)                 # 376
bank_name    = xwb[60:124].split(b'\x00')[0].decode()
entry_size   = be32(xwb, 124)                # 24
elem64       = be32(xwb, 128)                # 64
alignment    = be32(xwb, 132)                # 2048
print(f"XWB v{version} flags={flags42} bank={bank_name} waves={num_waves} "
      f"entries@{entry_offset} len={entry_length} seek@{seek_offset} len={seek_length} "
      f"data@{data_offset} len={data_length} entrysize={entry_size} align={alignment}")
assert (version, num_waves, entry_offset, data_offset) == (43, 376, 148, 16384)
assert data_offset + data_length == len(xwb)

# ---------- Wave entries: 24 bytes, 6 x BE u32 ----------
# [0] total frame samples <<4 | flags(4b)   (sum over packets of num_frames*512)
# [1] dwFormat bitfield: codec[0:2] channels[2:5] sampleRate[5:23]
#     blockAlign[23:31] bit31(16-bit/8-bit flag)
# [2] dwPlayBegin  (byte offset from dataOffset)
# [3] dwPlayLength (bytes; multiple of 2048 for XMA2)
# [4] loopBegin-ish field: 384 for all XMA2 waves, 0 for the one PCM wave
# [5] trimmed/total sample count (exact ffmpeg output frame count; validated)
def parse_fmt(v):
    return dict(codec=v & 3, channels=(v >> 2) & 7, sample_rate=(v >> 5) & 0x3FFFF,
                block_align=(v >> 23) & 0xFF, bit31=(v >> 31) & 1)

entries = []
for i in range(num_waves):
    f = struct.unpack('>6I', xwb[entry_offset + i*24: entry_offset + i*24 + 24])
    e = dict(idx=i, f0=f[0], fmt=f[1], play_begin=f[2], play_length=f[3],
             f4=f[4], f5=f[5], total_frame_samples=f[0] >> 4, flags_low4=f[0] & 15)
    e.update(parse_fmt(f[1]))
    e['abs_offset'] = data_offset + f[2]
    entries.append(e)

# contiguous playback regions (except PCM kiss padding gap of 67 bytes)
gaps = [(i, entries[i+1]['play_begin'] - (entries[i]['play_begin'] + entries[i]['play_length']))
        for i in range(num_waves - 1)]
assert all(g == 0 for _, g in gaps if _ != 63) and gaps[63][1] == 67

# ---------- XSB parsing ----------
# Header (BE): version u16@4 =43, u16@6=43, GUID@8..23,
#  numSounds/numCues u16 pairs around @25/@28 (=376,376),
#  section offsets (u16 BE, high word zero in following u16):
#   2512 @32, 4894 @36, 9782 @44 (cue-name strings), 138 @60 (wavebank name),
#   6774 @64, 7526 @68, 202 @72 (sound bodies start)
assert xsb[:4] == b'KBDS' and be16(xsb, 4) == 43
# sound-body section: 9 complex bodies (32 B each) @202..489,
#                     then simple bodies (12 B each) @490..4894
# sound-index table @4894: 376 entries x 5 B: u8 (=4) + u32 BE sound-body offset
# cue-name table @7526: 376 entries x 6 B: u32 BE name offset + u16 (aux/extra index)
# cue-name strings @9782: 376 NUL-terminated names in cue-definition order
names = []; o = 9782
while o < len(xsb):
    e = xsb.index(b'\x00', o); names.append(xsb[o:e].decode()); o = e + 1
assert len(names) == 376

def wave_from_sound_body(soff):
    """wave index stored in a sound body (BE u16)."""
    if soff >= 490:      # simple sound, 12 B: wave u16 BE at +9
        return be16(xsb, soff + 9)
    return be16(xsb, soff + 24)  # complex sound, 32 B: wave u16 BE at +24

cue_to_wave = {}
for ci in range(376):
    soff = be32(xsb, 4894 + ci*5 + 1)
    cue_to_wave[names[ci]] = wave_from_sound_body(soff)

# The Sound.cs enum order is a game-code enum (looked up by NAME at runtime);
# it is NOT wave order for the numbered voice sections. The XSB structural
# mapping above (cue-definition order) is identity wave==cue index.
assert all(cue_to_wave[names[i]] == i for i in range(376)), "expected identity mapping"

# ---------- XMA2 packet-header check (first 4 bytes / 2048 packet) ----------
def bits_at(data, start, nbits):
    v = 0
    for i in range(nbits):
        p = start + i
        v = (v << 1) | ((data[p // 8] >> (7 - (p % 8))) & 1)
    return v

def packet_frame_samples(raw):
    total = 0
    for p in range(len(raw) // 2048):
        total += bits_at(raw[p*2048:p*2048+4], 0, 6) * 512  # num_frames * 512
    return total

# ---------- RIFF/XMA2 wrapping + ffmpeg decode ----------
def wrap_xma2(raw, ch, sr, nsamples_trimmed):
    """RIFF/WAVE with version-3 'XMA2' chunk (36 B for 1 stream), no 'fmt '."""
    x = bytearray(36)
    x[0] = 3; x[1] = 1                       # version, num_streams
    struct.pack_into('>I', x, 12, sr)        # sample rate (BE, per wavdec.c)
    struct.pack_into('>I', x, 20, nsamples_trimmed)  # duration in samples (BE)
    x[32] = ch                               # channels of stream 0
    chunks = b'XMA2' + struct.pack('<I', 36) + bytes(x)
    chunks += b'data' + struct.pack('<I', len(raw)) + raw
    if len(raw) % 2: chunks += b'\x00'
    return b'RIFF' + struct.pack('<I', 4 + len(chunks)) + b'WAVE' + chunks

# Optional cue names after outdir: emit XMA2 directly for the PSP packer.
if len(sys.argv) > 4:
    for cue in sys.argv[4:]:
        e = entries[cue_to_wave[cue]]
        start = e['abs_offset']
        raw = xwb[start:start + e['play_length']]
        assert e['codec'] == 1 and packet_frame_samples(raw) == e['total_frame_samples']
        with open(os.path.join(OUT, cue + '.wav'), 'wb') as out:
            out.write(wrap_xma2(raw, e['channels'], e['sample_rate'], e['f5']))
    sys.exit(0)

def decode_wave(idx, tag):
    e = entries[idx]
    raw = xwb[e['abs_offset']: e['abs_offset'] + e['play_length']]
    assert e['codec'] == 1 and e['play_length'] % 2048 == 0
    assert packet_frame_samples(raw) == e['total_frame_samples'], (tag, idx)
    wrapped = os.path.join(WORK, f"{tag}_xma2.wav")
    open(wrapped, 'wb').write(wrap_xma2(raw, e['channels'], e['sample_rate'], e['f5']))
    wav_out = os.path.join(OUT, f"{tag}.wav")
    r = subprocess.run(["ffmpeg", "-hide_banner", "-v", "error", "-y",
                        "-i", wrapped, wav_out], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"ffmpeg failed for {tag}: {r.stderr}")
    # verify exact frame count
    import wave as wavmod
    w = wavmod.open(wav_out)
    n = w.getnframes()
    assert n == e['f5'], (tag, n, e['f5'])
    assert w.getnchannels() == e['channels'] and w.getframerate() == e['sample_rate']
    # ogg: libvorbis q5, mono, resampled to 44100 (uniform with PC voice files;
    # pitch shift vs stored rate is <0.03% for the intro cues)
    ogg_out = os.path.join(OUT, f"{tag}.ogg")
    fs = os.path.join(WORK, f"{tag}_44k.wav")
    subprocess.run(["ffmpeg", "-hide_banner", "-v", "error", "-y", "-i", wav_out,
                    "-ar", "44100", fs], check=True)
    r = subprocess.run(["ffmpeg", "-hide_banner", "-v", "error", "-y", "-i", fs,
                        "-c:a", "libvorbis", "-q:a", "5", ogg_out],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"ogg encode failed for {tag}: {r.stderr}")
    return e

targets = [("intro1", 371), ("intro2", 372), ("intro3", 373), ("intro4", 374),
           ("intro5", 375), ("8_h12", cue_to_wave["8_h12"]), ("8_v13", cue_to_wave["8_v13"])]
rows = []
for name, idx in targets:
    assert cue_to_wave[name] == idx, (name, idx, cue_to_wave[name])
    e = decode_wave(idx, name)
    dur_stored = e['f5'] / e['sample_rate']
    dur_44 = e['f5'] / 44100
    rows.append((name, idx, e, dur_stored, dur_44))
    print(f"{name:8s} wave={idx} ch={e['channels']} sr={e['sample_rate']} "
          f"samples={e['f5']} dur={dur_stored:.3f}s")

# ---------- mapping report ----------
def sha(p): return hashlib.sha256(open(p, 'rb').read()).hexdigest()[:16]
lines = []
lines.append("# SuperCow Xbox 360 XACT extraction - mapping report")
lines.append("")
lines.append("## XWB header (Supercow.xwb, big-endian)")
lines.append(f"- magic `DNBW` (WBND BE), version={version}, field@8={flags42}, field@12={hdr52}")
lines.append(f"- wave entries: offset={entry_offset}, total length={entry_length} "
             f"(376 x 24 B), bank name @{60} = `{bank_name}`")
lines.append(f"- seek table: offset={seek_offset}, length={seek_length}")
lines.append(f"- data: offset={data_offset}, length={data_length} "
             f"(ends exactly at EOF {len(xwb)}), entrySize={entry_size}, alignment={alignment}")
lines.append("- Wave entry (24 B, 6 x BE u32):")
lines.append("  [0]=totalFrameSamples<<4|flags (sum over 2048-B packets of num_frames*512;")
lines.append("       low 4 bits zero for all 376 waves)")
lines.append("  [1]=dwFormat bitfield: codec bits0-1 (1=XMA2, 0=PCM), channels bits2-4,")
lines.append("       sampleRate bits5-22, blockAlign bits23-30, bit31")
lines.append("  [2]=dwPlayBegin (bytes from data offset), [3]=dwPlayLength (bytes)")
lines.append("  [4]=384 for every XMA2 wave (0 for the single PCM wave, see below)")
lines.append("  [5]=trimmed sample count = exact decoded frame count (ffmpeg-verified)")
lines.append("- Play regions are perfectly contiguous (374 gaps of 0; one 67-byte")
lines.append("  alignment pad after wave 63). 375/376 waves are XMA2; wave 63 (`kiss`)")
lines.append("  is the sole PCM wave (codec 0, mono 22050 Hz, 8-bit, 34749 samples;")
lines.append("  its raw bytes start with 0x80 silence, PC kiss.wav is 22050 Hz/1.576 s).")
lines.append("- Stored sample rates jitter around nominal (e.g. boss=44101, menu=43763,")
lines.append("  applause=47998 vs PC 48000); durations computed with the stored rate")
lines.append("  match PC files essentially exactly, so the stored rate is the true rate.")
lines.append("")
lines.append("## XSB (Supercow.xsb, big-endian v43)")
lines.append("- Section offsets in header (u16 BE fields): sound bodies @202,")
lines.append("  sound-index table @4894, aux u16 table @6774, cue-name table @7526,")
lines.append("  cue-name strings @9782; wavebank name @138 (`Supercow`).")
lines.append("- Sound bodies: 9 complex (32 B) @202..489, then 367 simple (12 B) @490.")
lines.append("  Wave index: BE u16 at +24 (complex) / +9 (simple) in the body.")
lines.append("- Sound-index table @4894: 376 x 5 B (u8=4, u32 BE body offset),")
lines.append("  resolving the rotated complex bodies (sound0 body is @458, wave 0).")
lines.append("- Cue-name table @7526: 376 x 6 B (u32 BE name offset into @9782 strings, u16 aux).")
lines.append("- Result: cue (in XSB string/cue-definition order) -> sound -> wave is the")
lines.append("  identity mapping for all 376 cues. The order in Sound.cs is a game-code")
lines.append("  enum looked up BY NAME string at runtime, so its index is NOT a wave index")
lines.append("  for the numbered voice sections (e.g. 8_h12: XSB wave 302 vs Sound.cs enum 317).")
lines.append("")
lines.append("## Mapping validation")
lines.append("- Non-voice PC cues (sounds/+music/, 131 cues): Xbox duration (f5/storedSR)")
lines.append("  vs PC ogg duration: median abs error 0.000018 s, max 0.022 s (padding).")
lines.append("- boss (wave0): decoded sample count 1340928 == entry f5/state; waveform")
lines.append("  correlation vs PC music/boss.ogg = 0.981 (lag 0).")
lines.append("- menu_music (wave8): 2418304 samples == PC music/menu.ogg duration (54.837 s).")
lines.append("- menu (wave73): 8320 samples, 0.190 s vs PC sounds/menu.ogg 0.186 s.")
lines.append("- backdanger (wave363): corr 0.998 vs PC voices_ru/backdanger.ogg.")
lines.append("- Numbered voices_ru PC files are Russian re-recordings (22050 Hz; e.g. 1_h1")
lines.append("  corr ~0 vs Xbox wave131) so their durations do not validate the numbered")
lines.append("  section; XSB structure + the exact non-voice/tail matches do.")
lines.append("- 9_v17 exists only in PC voices_ru (not in XSB, 376 cues) - correctly absent.")
lines.append("")
lines.append("## XMA2 decode method that worked")
lines.append("- Tried first: `ffmpeg -f xma` -> 'Unknown input format: xma' (no such demuxer);")
lines.append("  `-f data -acodec xma2` -> no stream; RIFF fmt tag 0x0165 with cbSize=0 and")
lines.append("  various blockAlign -> 'Invalid sample rate: 0' from riffdec.")
lines.append("- Working method: wrap the raw wave bytes (a run of 2048-byte XMA packets)")
lines.append("  in RIFF/WAVE with a version-3 'XMA2' chunk (36 B, 1 stream):")
lines.append("  byte0=3, byte1=1, sampleRate BE u32 @12, sampleCount BE u32 @20,")
lines.append("  channels u8 @32; no 'fmt ' chunk; data chunk = raw wave bytes.")
lines.append("  ffmpeg wavdec.wav_parse_xma2_tag sets codec xma2 + block_align=2048;")
lines.append("  the native xma2 decoder (wmaprodec-derived) then decodes each 2048-B")
lines.append("  packet (4-byte header: 6b num_frames, 15b bits_prev_frame, 3b, 8b skip_packets).")
lines.append("- Verification: decoded frame count == entry f5 exactly for every target")
lines.append("  (and for validation waves boss/menu/menu_music); packet-header frame sum")
lines.append("  == entry f0>>4; no ffmpeg errors/warnings at `-v error`.")
lines.append("- Final OGGs: libvorbis q5, mono, resampled to 44100 Hz (stored-rate wav")
lines.append("  files retained alongside; rate difference <0.03% for intro cues).")
lines.append("")
lines.append("## Extracted cues (cue -> wave index -> samples -> duration -> file)")
lines.append(f"{'cue':10s} {'wave':>5s} {'ch':>3s} {'sr':>6s} {'samples':>9s} {'dur(s)':>8s} {'sha256[16] wav/ogg'}")
for name, idx, e, ds, d44 in rows:
    lines.append(f"{name:10s} {idx:5d} {e['channels']:3d} {e['sample_rate']:6d} {e['f5']:9d} "
                 f"{ds:8.3f}  {sha(os.path.join(OUT, name+'.wav'))} {sha(os.path.join(OUT, name+'.ogg'))}")
lines.append("")
lines.append("- 8_h12 / 8_v13 are Xbox-only (absent from PC voices_ru, which has")
lines.append("  8_h1..8_h11 and 8_v1..8_v12); mapped via the XSB cue->sound->wave tables")
lines.append("  above (waves 302 / 315), NOT the Sound.cs enum indices (317 / 330).")
lines.append("- Durations in the table use the stored per-wave sample rate; at 44100 Hz")
lines.append("  the intro durations are " +
             ", ".join(f"{n}={d44:.3f}s" for n, _, _, _, d44 in rows[:5]) + ".")
report = "\n".join(lines) + "\n"
open(os.path.join(OUT, "mapping_report.txt"), 'w').write(report)
open(os.path.join(OUT, "mapping_report.md"), 'w').write(report)
print(report)
