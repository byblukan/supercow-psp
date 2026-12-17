#!/usr/bin/env python3
"""Convert Supercow JPGA (_a_*.jpg = JPEG RGB + raw alpha tail) to RGBA8888 PNG or raw."""
import argparse, pathlib, subprocess, tempfile, struct, zlib, os, sys

def _decode_jpeg_prefix(rgb_jpg, src):
    """Decode a JPEG bitstream to RGBA8888. ffmpeg stops at the JPEG EOI itself."""
    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        jpg = td/'rgb.jpg'
        rgba = td/'rgb.rgba'
        jpg.write_bytes(rgb_jpg)
        probe = subprocess.check_output([
            'ffprobe','-v','error','-select_streams','v:0','-show_entries','stream=width,height',
            '-of','csv=s=x:p=0',str(jpg)
        ], text=True, stderr=subprocess.DEVNULL).strip()
        w,h = (int(value) for value in probe.split('x'))
        subprocess.check_call(['ffmpeg','-v','error','-y','-i',str(jpg),'-f','rawvideo','-pix_fmt','rgba',str(rgba)], stderr=subprocess.DEVNULL)
        rgb = rgba.read_bytes()
    if len(rgb) != w*h*4:
        raise ValueError(f'rgb size {len(rgb)} != {w}*{h}*4 for {src}')
    return w, h, rgb

def _split_jpga(d, src):
    """
    Split JPEG RGB from its raw alpha tail.

    FFD9 also occurs inside compressed scan data, and plain JPEGs such as
    characters/ulitka.jpg carry no alpha at all, so the first EOI is not
    automatically the right split point: try the first EOI, then walk the
    remaining candidates from the end until the tail length is either empty
    (opaque image) or exactly one byte per pixel.
    """
    first = d.find(b'\xff\xd9')
    if first < 0:
        raise ValueError(f'no JPEG EOI in {src}')
    positions = [first]
    i = d.rfind(b'\xff\xd9')
    while i >= 0 and len(positions) < 64:
        if i != first:
            positions.append(i)
        i = d.rfind(b'\xff\xd9', 0, i)
    last_error = None
    for eoi in positions:
        try:
            w, h, rgb = _decode_jpeg_prefix(d[:eoi+2], src)
        except (ValueError, subprocess.CalledProcessError) as error:
            last_error = error
            continue
        alpha = d[eoi+2:]
        if len(alpha) == 0:
            return w, h, rgb, b''
        if len(alpha) == w * h:
            return w, h, rgb, alpha
        last_error = ValueError(f'alpha size {len(alpha)} != {w}*{h} for {src}')
    raise last_error

def _decode_via_ffmpeg(src: pathlib.Path):
    with tempfile.TemporaryDirectory() as td:
        rgba = pathlib.Path(td) / 'out.rgba'
        probe = subprocess.check_output([
            'ffprobe', '-v', 'error', '-select_streams', 'v:0',
            '-show_entries', 'stream=width,height', '-of', 'csv=s=x:p=0', str(src)
        ], text=True, stderr=subprocess.DEVNULL).strip()
        w, h = (int(value) for value in probe.split('x'))
        subprocess.check_call([
            'ffmpeg', '-v', 'error', '-y', '-i', str(src),
            '-f', 'rawvideo', '-pix_fmt', 'rgba', str(rgba)
        ], stderr=subprocess.DEVNULL)
        data = rgba.read_bytes()
    if len(data) != w * h * 4:
        raise ValueError(f'rgba size {len(data)} != {w}*{h}*4 for {src}')
    return w, h, data


def decode_jpga(src: pathlib.Path):
    if src.suffix.lower() not in ('.jpg', '.jpeg'):
        return _decode_via_ffmpeg(src)
    d = src.read_bytes()
    w, h, rgb, alpha = _split_jpga(d, src)
    out = bytearray(rgb)
    for i in range(w*h):
        out[i*4+3] = alpha[i] if i < len(alpha) else 255
    return w,h,bytes(out)

def write_png(path, w, h, rgba):
    def chunk(t,b):
        c=struct.pack('>I',len(b))+t+b
        return c+struct.pack('>I',zlib.crc32(c[4:])&0xffffffff)
    raw=b''.join(b'\x00'+rgba[y*w*4:(y+1)*w*4] for y in range(h))
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(raw,9))+chunk(b'IEND',b''))

def write_raw(path, w, h, rgba):
    # simple header: 'SCPT' u16 w u16 h u32 fmt(0=RGBA8888,1=RGBA4444) + data
    path.write_bytes(b'SCPT'+struct.pack('<HHI',w,h,0)+rgba)

def resize_rgba(w, h, rgba, max_size):
    if max_size <= 0:
        return w, h, rgba
    new_w, new_h = w, h
    while max(new_w, new_h) > max_size:
        new_w = max(1, new_w // 2)
        new_h = max(1, new_h // 2)
    if (new_w, new_h) == (w, h):
        return w, h, rgba
    out = bytearray(new_w * new_h * 4)
    for y in range(new_h):
        sy = y * h // new_h
        for x in range(new_w):
            sx = x * w // new_w
            src = (sy * w + sx) * 4
            dst = (y * new_w + x) * 4
            out[dst:dst+4] = rgba[src:src+4]
    return new_w, new_h, bytes(out)


def rgba_to_4444(rgba):
    out=bytearray(len(rgba)//2)
    j=0
    for i in range(0,len(rgba),4):
        r,g,b,a=rgba[i:i+4]
        v=((r>>4)&0xF) | (((g>>4)&0xF)<<4) | (((b>>4)&0xF)<<8) | (((a>>4)&0xF)<<12)
        out[j]=v&0xFF; out[j+1]=(v>>8)&0xFF; j+=2
    return bytes(out)

def write_raw4444(path, w, h, rgba):
    path.write_bytes(b'SCPT'+struct.pack('<HHI',w,h,1)+rgba_to_4444(rgba))

def swizzle_fast(data, width_bytes, height):
    """PSP GE swizzle, 16-byte x 8-row blocks (pspsdk samples/gu/blit/blit.c)."""
    assert width_bytes % 16 == 0 and height % 8 == 0
    block_w = width_bytes // 16
    block_h = height // 8
    src_pitch = (width_bytes - 16) // 4
    out = bytearray(len(data))
    dst = 0
    for by in range(block_h):
        ysrc = by * width_bytes * 8
        for bx in range(block_w):
            xsrc = ysrc + bx * 16
            for j in range(8):
                src = xsrc + j * width_bytes
                for k in range(4):
                    off = src + k * 4
                    out[dst:dst+4] = data[off:off+4]
                    dst += 4
                xsrc += 0  # blocks are 4 u32 per row
                src = xsrc + (j + 1) * width_bytes
            # next block starts +16 bytes from current row band
            ysrc += 16
    # above loop is wrong for multi-block rows; use canonical implementation below
    out = bytearray(len(data))
    dst = 0
    for blocky in range(height // 8):
        ysrc = blocky * width_bytes * 8
        for blockx in range(width_bytes // 16):
            xsrc = ysrc + blockx * 16
            src = xsrc
            for j in range(8):
                for k in range(4):
                    off = src + k * 4
                    out[dst:dst+4] = data[off:off+4]
                    dst += 4
                src += width_bytes
    return bytes(out)

def write_raw4444_swizzled(path, w, h, rgba):
    data = rgba_to_4444(rgba)
    sw = swizzle_fast(data, w * 2, h)
    path.write_bytes(b'SCPT'+struct.pack('<HHI',w,h,2)+sw)

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('dst')
    ap.add_argument('--raw', action='store_true')
    ap.add_argument('--swizzle', action='store_true')
    ap.add_argument('--max-size', type=int, default=0)
    args=ap.parse_args()
    w,h,rgba=decode_jpga(pathlib.Path(args.src))
    w,h,rgba=resize_rgba(w,h,rgba,args.max_size)
    dst=pathlib.Path(args.dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if args.swizzle:
        write_raw4444_swizzled(dst,w,h,rgba)
    elif args.raw or dst.suffix.lower()=='.rgba':
        write_raw(dst,w,h,rgba)
    else:
        write_png(dst,w,h,rgba)
    print(dst,w,h)

if __name__=='__main__':
    main()
