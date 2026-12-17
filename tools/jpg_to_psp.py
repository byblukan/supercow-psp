#!/usr/bin/env python3
"""Convert a plain JPEG into swizzled PSP RGBA4444 (SCPT container)."""
import argparse
import pathlib
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("src", type=pathlib.Path)
    parser.add_argument("dst", type=pathlib.Path)
    parser.add_argument("--max-size", type=int, default=0)
    args = parser.parse_args()

    dims = subprocess.check_output([
        "ffprobe", "-v", "error", "-select_streams", "v:0",
        "-show_entries", "stream=width,height", "-of", "csv=s=x:p=0", str(args.src)
    ], text=True).strip()
    width, height = (int(value) for value in dims.split("x"))
    if width < 1 or height < 1 or width > 512 or height > 512:
        raise SystemExit(f"unsupported PSP texture size: {width}x{height}")

    with tempfile.TemporaryDirectory() as temp_dir:
        rgba_path = pathlib.Path(temp_dir) / "image.rgba"
        subprocess.run([
            "ffmpeg", "-v", "error", "-y", "-i", str(args.src),
            "-f", "rawvideo", "-pix_fmt", "rgba", str(rgba_path)
        ], check=True)
        rgba = rgba_path.read_bytes()

    if len(rgba) != width * height * 4:
        raise SystemExit("decoded JPEG has an unexpected byte count")
    if width & (width - 1) or height & (height - 1):
        raise SystemExit(f"PSP texture dimensions must be powers of two: {width}x{height}")

    linear = bytearray(width * height * 2)
    dst = 0
    for src in range(0, len(rgba), 4):
        r, g, b, a = rgba[src:src + 4]
        pixel = (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12)
        linear[dst] = pixel & 0xFF
        linear[dst + 1] = pixel >> 8
        dst += 2

    row_bytes = width * 2
    if row_bytes % 16 or height % 8:
        raise SystemExit("swizzled texture stride/height do not match PSP block sizes")
    swizzled = bytearray(len(linear))
    dst = 0
    for block_y in range(height // 8):
        band = block_y * row_bytes * 8
        for block_x in range(row_bytes // 16):
            src = band + block_x * 16
            for row in range(8):
                swizzled[dst:dst + 16] = linear[src:src + 16]
                dst += 16
                src += row_bytes

    args.dst.parent.mkdir(parents=True, exist_ok=True)
    args.dst.write_bytes(b"SCPT" + struct.pack("<HHI", width, height, 2) + swizzled)
    print(f"{args.dst} {width} {height}")


if __name__ == "__main__":
    main()
