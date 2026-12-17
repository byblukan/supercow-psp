# xnb_lzx — XNA XNB (LZX) decompressor

Decompresses Xbox 360 SuperCow XNB files (`platform='x'`, version 3,
flags `0x80` = LZX-compressed) to their payload, using libmspack's LZX
decoder. Works on all 513 XNB files in the Xbox 360 content tree
(494 compressed + 19 uncompressed).

## Build

```sh
make            # produces ./xnb_lzx  (gcc, no other deps)
```

Self-contained: `xnb_lzx.c` (harness) + `lzxd_xnb.c` (vendored libmspack
`lzxd.c`, one local patch — see below) + headers vendored verbatim in
`mspack/` from https://github.com/kyz/libmspack. The build does not
depend on the upstream clone (not vendored here).

## Usage

```sh
./xnb_lzx <in.xnb> [out]     # out omitted or "-" = stdout (binary)
./xnb_lzx in.xnb out.bin     # diagnostics (frame trace) go to stderr
echo $?                      # 0 = success, output size verified vs header
```

Uncompressed XNB files (flags `0x80` clear) are copied through
(payload = file bytes after the 10-byte header).

## How it works

XNB header: `"XNB" + platform + version + flags + u32LE total_size`;
if compressed, `u32LE decompressed_size` at offset 10, LZX frames
from offset 14. Per frame (MonoGame/FNA `ContentManager` framing):

```
hi = byte
if hi == 0xFF: frame_size = BE16, block_size = BE16     # 5-byte header
else:          block_size = BE16(hi, byte), frame_size = 0x8000
<block_size bytes of LZX data -> frame_size bytes out>
```

`lzxd_init(window_bits=16, reset_interval=0, output_length=decompressed_size)`;
one `lzxd_decompress(frame_size)` call per frame. Decoder state
(window, R0/R1/R2, Huffman tables, intel header) persists across
frames, but the *bit buffer* does not: after each frame the harness
resets `lzx->{i_ptr,i_end,bit_buffer,bits_left,input_end}` and seeks
the input to `frame_start + header_len + block_size`, exactly like
MonoGame (fresh `BitBuffer` per `Decompress()` call + input seek).
This matters because the bit reader reads ahead past the end of a
frame's blocks into the next frame header.

**Local libmspack patch** (`lzxd_xnb.c`, diff vs upstream shown at the
top of that file): stock `lzxd_decompress()` pre-decodes one extra
frame when the request is an exact multiple of 32 KiB
(`end_frame = (offset+out_bytes)/32768 + 1`) — harmless for continuous
CAB streams, fatal for XNB (it would consume the next frame header
as LZX bits; frame 0 then fails with `MSPACK_ERR_DECRUNCH`). The
patch gates the frame loop on `out_bytes > 0` as well, deferring that
decode to the next call, after the seek/reset above. Nothing else
changed.

## Validation

From the project root, convert the Xbox levels with your locally extracted Xbox 360 content:

```sh
xbox_check_dir=$(mktemp -d)
python3 tools/xnb_decode.py levels \
  ref-xbox360/584E07D1/Content/data/levels "$xbox_check_dir" \
  --pc game-data/game/data/levels
```

`xnb_decode.py` builds `xnb_lzx` on first use. `tools/build_dist.py` uses this conversion automatically when the Xbox content tree is present; otherwise it falls back to the PC `.lev` files.

Recorded decoder validation for three example files:

1. **`_a_coin1_jpg.xnb`** — decompressed size **262219** ✓.
   First bytes: `01 2f "Microsoft.Xna.Framework.Content.Texture2DReader" 00…`
   (reader count 1; the `0x2f` is the 7-bit string length 47 = '/',
   hence the apparent leading slash in a raw dump). Reader table:
   `[("Microsoft.Xna.Framework.Content.Texture2DReader", 0)]`,
   shared=0, primary=1, payload data at offset 55.
2. **`level01_lev.xnb`** — 272337 bytes. Parsed per
   `SuperCow.LevelReader` (levelname string, objcount, back/task/music,
   objects, then 6·64·256·2 ground sbytes landing **exactly on EOF**):
   `levelname=''`, `objcount=1084`, `curlevelback/task/music = 0/0/0`.
   PC `game-data/.../level01.lev`: `levelname=` (empty),
   `numlevelobjs=1084`, 1084 `<objN/>` blocks — **match** ✓.
   obj0 both sides: `decor3`, rect ≈ `{-499.51, 17.62, -495.51, 13.62}`
   (PC text rounds to 2 dp). Reader:
   `SuperCow.LevelReader, SuperCow, Version=1.0.0.0, Culture=neutral`.
3. **`hud_jpg.xnb`** — 793075 bytes. Texture2DReader payload:
   **format_raw=1, width=305, height=650, mipcount=1, mip0=793000 bytes**
   (= 305·650·4, payload consumed exactly) ✓.
   For XNB version < 5 the format int is a legacy XNA3 value
   (FNA `Texture2DReader.cs`): **1 = ColorBgraEXT** (32-bit ABGR;
   matches byte 0 of every 4-byte pixel being 0xFF alpha),
   28=Dxt1, 30=Dxt3, 32=Dxt5. (MonoGame/XNA4 ordinal 1 = Bgr565
   does not apply to these version-3 files.)
   Bonus, coin texture: format=1, 256×256, 1 mip, 262144 bytes.

Recorded bulk check: all **513** corpus XNBs
decompress with exit 0 and size exact vs their headers (175,116,100
bytes total out); all 223 Texture2DReader-first payloads parse
exactly to EOF (222× format 1, 1× format 28/Dxt1).

## Files

| file | what |
|---|---|
| `xnb_lzx.c` | harness: XNB header/frame parsing, stdio `mspack_system` |
| `lzxd_xnb.c` | vendored libmspack `lzxd.c` + the one patch described above |
| `mspack/*.h` | libmspack headers, verbatim |
| `Makefile` | `make` / `make clean` |
| `xnb_lzx` | built binary |
