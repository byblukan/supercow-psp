#!/usr/bin/env python3
"""Build the PSP XMB (game-menu) artwork for Supercow from its Steam page.

The script downloads the public Steam Store assets for Supercow (appid
1883570), takes a short clip from the H.264 trailer, and converts everything
to the files pack-pbp expects in port/xmb/:

    ICON0.PNG   144x80  still menu icon      (capsule_616x353 resized)
    PIC1.PNG    480x272 background           (page_bg_raw resized)
    PIC0.PNG    310x180 transparent logo     (title cut out of capsule_616x353)
    ICON1.PMF   144x80  animated icon        (trailer clip, PSMF0014)
    SND0.AT3    44.1k stereo ATRAC3 LP4 loop (trailer clip audio)

These are original Supercow game assets and stay local (port/xmb/ and
tools/.cache/ are gitignored).  They are never part of the public source tree.

Dependencies: Python 3 + Pillow, ffmpeg/ffprobe with libx264, and atracdenc.
If atracdenc is not on PATH the script downloads and builds atracdenc 0.2.3
into tools/.cache/ (needs cmake, C++17 compiler and libsndfile headers), or
pass --atracdenc /path/to/atracdenc.
"""
import argparse
import hashlib
import json
import math
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.parse
import urllib.request
import wave
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[1]
APPID = 1883570
STEAM_API = "https://store.steampowered.com/api/appdetails?appids={appid}&l=english&cc=us"
ATRACDENC_VERSION = "0.2.3"
ATRACDENC_URL = ("https://github.com/dcherednik/atracdenc/releases/download/"
                 f"{ATRACDENC_VERSION}/atracdenc-{ATRACDENC_VERSION}.tar.xz")
USER_AGENT = "Mozilla/5.0 (X11; Linux x86_64) supercow-psp-xmb-builder/1.0"

# PNG sizes from the PSP XMB documentation (see skill-psp-developer).
ICON0_SIZE = (144, 80)
PIC0_SIZE = (310, 180)
PIC1_SIZE = (480, 272)

# ATRAC3 LP4 RIFF constants measured from the atracdenc/PSP SND0 format.
ATRAC3_FMT = bytes.fromhex(
    "7002020044ac00004c200000c00000000e00010044ac00000100010001000000")
ATRAC3_BLOCK = 192
ATRAC3_DELAY = 1024
ATRAC3_SAMPLE_RATE = 44100


class BuildError(Exception):
    pass


def run(argv, cwd=None, quiet=False):
    if not quiet:
        print("+", " ".join(str(x) for x in argv))
    result = subprocess.run([str(x) for x in argv], cwd=cwd,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True)
    if result.returncode != 0:
        tail = (result.stdout + "\n" + result.stderr).strip()
        raise BuildError("command failed (%d): %s\n%s" %
                         (result.returncode, " ".join(str(x) for x in argv),
                          tail[-3000:]))
    return result.stdout


def download(url, destination):
    """Download url to destination atomically; reuse an existing file."""
    destination = pathlib.Path(destination)
    if destination.is_file() and destination.stat().st_size > 0:
        return destination
    destination.parent.mkdir(parents=True, exist_ok=True)
    tmp = destination.with_name(destination.name + ".part")
    print("download:", url)
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=60) as response, open(tmp, "wb") as out:
        shutil.copyfileobj(response, out)
    if tmp.stat().st_size == 0:
        tmp.unlink()
        raise BuildError("empty download: %s" % url)
    os.replace(tmp, destination)
    return destination


def url_suffix(url):
    return hashlib.sha1(url.encode("utf-8")).hexdigest()[:12]


def steam_details(appid, cache):
    api = STEAM_API.format(appid=appid)
    request = urllib.request.Request(api, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=60) as response:
        data = json.load(response)
    if str(appid) not in data or not data[str(appid)].get("success"):
        raise BuildError("Steam appdetails returned no data for appid %s" % appid)
    details = data[str(appid)]["data"]
    (cache / "appdetails.json").write_text(json.dumps(data, ensure_ascii=False,
                                                       indent=2), encoding="utf-8")
    return details


def steam_image(details, key, cache, filename=None):
    url = details.get(key)
    if not url and filename and details.get("header_image"):
        # The store API exposes header.jpg but not the sibling 616x353
        # capsule; the store page uses the same directory and ?t= stamp.
        parsed = urllib.parse.urlsplit(details["header_image"])
        if parsed.scheme:
            url = urllib.parse.urlunsplit(parsed._replace(
                path=parsed.path.rsplit("/", 1)[0] + "/" + filename))
    if not url:
        raise BuildError("Steam appdetails has no %s" % key)
    name = key + "_" + url_suffix(url) + "_" + (filename or "image") + ".jpg"
    return download(url, cache / "images" / name)


# --------------------------------------------------------------------------
# Images: ICON0/PIC0/PIC1
# --------------------------------------------------------------------------
def build_images(details, cache, out, quiet=False):
    from PIL import Image, ImageFilter

    capsule_path = steam_image(details, "capsule_616x353", cache,
                               filename="capsule_616x353.jpg")
    background_path = steam_image(details, "background_raw", cache)
    capsule = Image.open(capsule_path).convert("RGB")
    background = Image.open(background_path).convert("RGB")

    icon = capsule.resize(ICON0_SIZE, Image.Resampling.LANCZOS)
    icon.save(out / "ICON0.PNG", format="PNG", optimize=True)
    pic1 = background.resize(PIC1_SIZE, Image.Resampling.LANCZOS)
    pic1.save(out / "PIC1.PNG", format="PNG", optimize=True)

    # The "Supercow" title sits across the top of the capsule art in yellow
    # with a dark outline on a blue/purple background.  Find its yellow core
    # in the top quarter, grow a dark outline ring and place it near the
    # bottom of the transparent 310x180 PIC0 overlay (as in the local asset).
    w, h = capsule.size
    pixels = capsule.load()
    top_limit = int(h * 0.27)
    mask = Image.new("L", (w, h), 0)
    mask_px = mask.load()
    for y in range(top_limit):
        for x in range(w):
            r, g, b = pixels[x, y]
            if r > 150 and g > 85 and b < 120 and r > g * 1.05 and g > b:
                mask_px[x, y] = 255
    bbox = mask.getbbox()
    if not bbox:
        raise BuildError("could not find the Supercow title on the Steam capsule")
    x0, y0, x1, y1 = bbox
    margin = 6
    x0 = max(0, x0 - margin)
    y0 = max(0, y0 - margin)
    x1 = min(w, x1 + margin)
    y1 = min(h, y1 + margin)
    crop = capsule.crop((x0, y0, x1, y1))
    core = mask.crop((x0, y0, x1, y1))
    outline = core.filter(ImageFilter.MaxFilter(5))

    logo = Image.new("RGBA", crop.size, (0, 0, 0, 0))
    src = crop.load()
    lpx = logo.load()
    cpx = core.load()
    opx = outline.load()
    for y in range(crop.height):
        for x in range(crop.width):
            if cpx[x, y] > 64:
                r, g, b = src[x, y]
                lpx[x, y] = (r, g, b, 255)
            elif opx[x, y] > 64:
                lpx[x, y] = (64, 30, 6, 235)

    max_width = PIC0_SIZE[0] - 10
    target_w = min(max_width, logo.width)
    target_h = max(1, int(round(logo.height * target_w / logo.width)))
    logo = logo.resize((target_w, target_h), Image.Resampling.LANCZOS)
    pic0 = Image.new("RGBA", PIC0_SIZE, (0, 0, 0, 0))
    paste_x = (PIC0_SIZE[0] - target_w) // 2
    paste_y = PIC0_SIZE[1] - 6 - target_h
    if paste_y < 0:
        paste_y = 0
    pic0.alpha_composite(logo, (paste_x, paste_y))
    pic0.save(out / "PIC0.PNG", format="PNG", optimize=True)
    if not quiet:
        print("images: ICON0 %dx%d, PIC0 %dx%d, PIC1 %dx%d" %
              (ICON0_SIZE + PIC0_SIZE + PIC1_SIZE))


# --------------------------------------------------------------------------
# Steam trailer via DASH (HLS-only fallback is not needed for app 1883570)
# --------------------------------------------------------------------------
def parse_iso8601_duration(text):
    match = re.match(r"PT(?:(\d+)H)?(?:(\d+)M)?(?:(\d+(?:\.\d+)?)S)?$", text or "")
    if not match:
        return 0.0
    h, m, s = match.groups()
    return int(h or 0) * 3600 + int(m or 0) * 60 + float(s or 0)


def local_name(element):
    return element.tag.rsplit("}", 1)[-1]


def fetch_dash_tracks(mpd_url, cache, clip_start, clip_length, quiet=False):
    work = cache / "trailer" / url_suffix(mpd_url)
    work.mkdir(parents=True, exist_ok=True)
    mpd_path = download(mpd_url, work / "manifest.mpd")
    root = ET.parse(mpd_path).getroot()
    total_duration = parse_iso8601_duration(root.attrib.get("mediaPresentationDuration", ""))
    adaptations = [el for el in root.iter() if local_name(el) == "AdaptationSet"]

    def pick_track(content_type):
        candidates = []
        for adaptation in adaptations:
            if adaptation.attrib.get("contentType") != content_type:
                continue
            for rep in adaptation:
                if local_name(rep) != "Representation":
                    continue
                template = next((c for c in rep if local_name(c) == "SegmentTemplate"), None)
                if template is None:
                    template = next((c for c in adaptation if local_name(c) == "SegmentTemplate"), None)
                if template is None:
                    continue
                if rep.attrib.get("mimeType", "").split("/")[0] not in (
                        "video" if content_type == "video" else "audio", "application", ""):
                    continue
                if content_type == "video" and rep.attrib.get("mimeType") not in (
                        "video/mp4", None):
                    continue
                bandwidth = int(rep.attrib.get("bandwidth", "999999999"))
                candidates.append((bandwidth, rep, template))
        if not candidates:
            raise BuildError("no %s representation with SegmentTemplate in DASH manifest" % content_type)
        candidates.sort(key=lambda item: item[0])
        # For video use the lower-bandwidth 540x360 track (lighter download);
        # audio has a single AAC representation.  Both are re-encoded below.
        return candidates[0]

    tracks = {}
    for content_type, wanted in (("video", clip_start + clip_length), ("audio", clip_start + clip_length)):
        bandwidth, rep, template = pick_track(content_type)
        rep_id = rep.attrib["id"]
        timescale = int(template.attrib["timescale"])
        seg_duration = int(template.attrib["duration"]) / float(timescale)
        start_number = int(template.attrib.get("startNumber", "1"))
        if total_duration > 0:
            total_segments = max(1, int(math.ceil(total_duration / seg_duration)))
        else:
            total_segments = max(1, int(math.ceil(wanted / seg_duration)) + 2)
        last_segment = min(total_segments, int(math.ceil(wanted / seg_duration)) + 1)
        count = max(1, last_segment - start_number + 1)

        def expand(pattern, number):
            value = pattern.replace("$RepresentationID$", rep_id)
            value = value.replace("$Number%05d$", "%05d" % number)
            value = value.replace("$Number$", str(number))
            return urllib.parse.urljoin(mpd_url, value)

        init_name = f"{content_type}_init.m4s"
        init_url = expand(template.attrib["initialization"], start_number)
        parts = [download(init_url, work / init_name).read_bytes()]
        for number in range(start_number, start_number + count):
            seg_url = expand(template.attrib["media"], number)
            seg_path = work / f"{content_type}_{number:05d}.m4s"
            parts.append(download(seg_url, seg_path).read_bytes())
        track_path = work / f"{content_type}.mp4"
        track_path.write_bytes(b"".join(parts))
        tracks[content_type] = track_path
        if not quiet:
            print("trailer %s: rep %s, %d segment(s)" % (content_type, rep_id, count))
    return tracks["video"], tracks["audio"]


# --------------------------------------------------------------------------
# H.264 Annex-B -> PSMF0014 (video-only XMB animated icon)
# --------------------------------------------------------------------------
PACK = 2048
FRAME_TICKS = 3003          # 30000/1001 fps in 90 kHz ticks
MUX_RATE = 25000           # MPEG-2 PS mux rate
SCR_LEAD = 36000           # first DTS - 0.4 s
RECOVERY_SEI = bytes.fromhex("060601c480")


def split_annex_b(data):
    matches = list(re.finditer(b"\x00\x00(?:\x00)?\x01", data))
    nals = []
    for index, match in enumerate(matches):
        start = match.end()
        end = matches[index + 1].start() if index + 1 < len(matches) else len(data)
        nal = data[start:end].rstrip(b"\x00")
        if nal:
            nals.append(nal)
    return nals


def encode_access_units(es):
    nals = split_annex_b(es)
    if not nals:
        raise BuildError("ffmpeg produced no H.264 NAL units")
    if nals[0][0] & 0x1f != 9:
        raise BuildError("H.264 stream must start with an AUD (aud=1 in x264 params)")
    units = []
    current = None
    for nal in nals:
        nal_type = nal[0] & 0x1f
        if nal_type == 9:
            if current:
                units.append(current)
            current = [nal]
        else:
            if current is None:
                raise BuildError("H.264 data before the first AUD")
            current.append(nal)
    if current:
        units.append(current)

    encoded = []
    for index, unit in enumerate(units):
        types = [n[0] & 0x1f for n in unit]
        vcl = [n for n in unit if (n[0] & 0x1f) in (1, 5)]
        if not vcl:
            raise BuildError("access unit %d has no picture" % index)
        idr = any((n[0] & 0x1f) == 5 for n in vcl)
        if idr and (7 not in types or 8 not in types):
            raise BuildError("IDR access unit %d lacks SPS/PPS (repeat-headers=1)" % index)
        if idr and 6 not in types:
            pos = next(i for i, n in enumerate(unit) if (n[0] & 0x1f) in (1, 5))
            unit = unit[:pos] + [RECOVERY_SEI] + unit[pos:]
        if index == 0 and not idr:
            raise BuildError("first H.264 access unit is not an IDR picture")
        payload = bytearray()
        for nal in unit:
            if (nal[0] & 0x1f) in (9, 7, 8):
                payload += b"\x00\x00\x00\x01" + nal
            else:
                payload += b"\x00\x00\x01" + nal
        if len(payload) > 0xffff:
            raise BuildError("access unit %d is %d bytes (max 65535)" % (index, len(payload)))
        encoded.append({"bytes": bytes(payload), "idr": idr})
    return encoded


def ts5(prefix, ticks):
    return bytes([(prefix << 4) | (((ticks >> 30) & 7) << 1) | 1,
                  (ticks >> 22) & 0xff,
                  (((ticks >> 15) & 0x7f) << 1) | 1,
                  (ticks >> 7) & 0xff,
                  ((ticks & 0x7f) << 1) | 1])


def pack_header(scr27):
    base, ext = scr27 // 300, scr27 % 300
    return bytes([
        0x00, 0x00, 0x01, 0xba,
        0x44 | (((base >> 30) & 7) << 3) | ((base >> 28) & 3),
        (base >> 20) & 0xff,
        (((base >> 15) & 0x1f) << 3) | 0x04 | ((base >> 13) & 3),
        (base >> 5) & 0xff,
        ((base & 0x1f) << 3) | 0x04 | ((ext >> 7) & 3),
        ((ext & 0x7f) << 1) | 1,
        (MUX_RATE >> 14) & 0xff,
        (MUX_RATE >> 6) & 0xff,
        ((MUX_RATE & 0x3f) << 2) | 3,
        0xf8,
    ])


def system_header(pstd_kb):
    body = bytes([
        0x80 | ((MUX_RATE >> 15) & 0x7f),
        (MUX_RATE >> 7) & 0xff,
        ((MUX_RATE & 0x7f) << 1) | 1,
        0x80, 0xf0, 0x7f,
        0xb9, 0xe0 | ((pstd_kb >> 8) & 0x1f), pstd_kb & 0xff,
        0xbd, 0xe3, 0x08,
    ])
    return b"\x00\x00\x01\xbb" + struct.pack(">H", len(body)) + body


def pes_packet(sid, payload, pts=None, dts=None, pstd_kb=None, stuffing=0):
    optional = bytearray()
    flags = 0
    if pts is not None:
        flags |= 0xc0
        optional += ts5(3, pts) + ts5(1, dts)
    if pstd_kb is not None:
        flags |= 0x01
        optional += bytes([0x1e, 0x60 | ((pstd_kb >> 8) & 0x1f), pstd_kb & 0xff])
    optional += b"\xff" * stuffing
    body = bytes([0x81, flags, len(optional)]) + optional + payload
    return b"\x00\x00\x01" + bytes([sid]) + struct.pack(">H", len(body)) + body


def padding_packet(total):
    return b"\x00\x00\x01\xbe" + struct.pack(">H", total - 6) + b"\xff" * (total - 6)


def rap_packet(sid, pack_offsets, sizes):
    body = bytearray([1, sid])
    body += struct.pack(">4H", *pack_offsets[:4])
    body += b"\x00\x00\x00\x00"
    body += struct.pack(">HH", 2 + 4 * len(sizes), len(sizes))
    for size in sizes:
        body += struct.pack(">HH", 0x0080, size)
    return b"\x00\x00\x01\xbf" + struct.pack(">H", len(body)) + bytes(body)


def mux_psmf(es, width, height, vbv_kbit=600, version=b"0014"):
    aus = encode_access_units(es)
    if width % 16 or height % 16:
        raise BuildError("video dimensions must be multiples of 16")
    pstd_kb = int(math.ceil(vbv_kbit * 1000.0 / 8.0 / 1024.0)) + 6
    first_pts = 90000
    gop_starts = [i for i, au in enumerate(aus) if au["idr"]]
    if not gop_starts or gop_starts[0] != 0:
        raise BuildError("the first access unit is not an IDR")
    gop_ends = gop_starts[1:] + [len(aus)]
    packs = []          # [bytearray 2048]
    pack_dts = []
    pack_ticks = int(math.ceil(PACK * 27e6 / (MUX_RATE * 50.0)))

    for gop_index in range(len(gop_starts)):
        a, b = gop_starts[gop_index], gop_ends[gop_index]
        if b - a > 490:
            raise BuildError("GOP of %d access units is too long for the RAP record" % (b - a))
        data = b"".join(au["bytes"] for au in aus[a:b])
        starts, offset = [], 0
        for au in aus[a:b]:
            starts.append(offset)
            offset += len(au["bytes"])
        ends = [starts[i] + len(aus[a + i]["bytes"]) - 1 for i in range(b - a)]
        rap_len = 24 + 4 * (b - a)
        rap_pack_index = len(packs)
        placed = []         # (first payload byte, last payload byte, pack index)
        pos = 0
        first = True
        next_au = 0
        while pos < len(data) or first:
            prefix = bytearray(14)      # pack header filled after SCR is known
            room = PACK - 14
            if first:
                syshdr = system_header(pstd_kb)
                prefix += syshdr
                prefix += bytes(rap_len)        # RAP record placeholder
                room -= len(syshdr) + rap_len
            while next_au < len(starts) and starts[next_au] < pos:
                next_au += 1
            left = len(data) - pos
            extra = 3 if first else 0
            cap_plain = room - 9 - extra
            if first or (next_au < len(starts) and starts[next_au] < pos + cap_plain - 10):
                capacity = room - 9 - 10 - extra
                au_index = next_au
                pts = first_pts + FRAME_TICKS * (a + au_index)
                take = min(capacity, left)
                timestamps = (pts, pts - FRAME_TICKS)
            else:
                capacity = cap_plain
                take = min(capacity, left)
                timestamps = None
            free = capacity - take
            stuffing = 0
            if 0 < free < 6:
                stuffing, free = free, 0
            payload = data[pos:pos + take]
            pes = pes_packet(0xe0, payload, *(timestamps or (None, None)),
                             pstd_kb=pstd_kb if first else None,
                             stuffing=stuffing)
            pack = prefix + pes
            if free:
                pack += padding_packet(free)
            if len(pack) != PACK:
                raise BuildError("internal PSMF pack size %d" % len(pack))
            packs.append(pack)
            if take:
                first_au = max(i for i in range(len(starts)) if starts[i] <= pos)
                dts = first_pts + FRAME_TICKS * (a + first_au) - FRAME_TICKS
                placed.append((pos, pos + take - 1, len(packs) - 1))
            else:
                dts = first_pts + FRAME_TICKS * (b - 1) - FRAME_TICKS
            pack_dts.append(dts)
            pos += take
            first = False

        def pack_of_byte(byte):
            for lo, hi, pi in placed:
                if lo <= byte <= hi:
                    return pi
            raise BuildError("internal: payload byte %d was not packed" % byte)

        offsets = []
        for j in range(4):
            offsets.append((pack_of_byte(ends[j]) - rap_pack_index)
                           if j < len(ends) else 0xffff)
        record = rap_packet(0xe0, offsets, [len(aus[k]["bytes"]) for k in range(a, b)])
        if len(record) != rap_len:
            raise BuildError("internal RAP record length mismatch")
        record_pos = 14 + len(system_header(pstd_kb))
        packs[rap_pack_index][record_pos:record_pos + rap_len] = record

    stream = bytearray()
    scr = None
    for pack, dts in zip(packs, pack_dts):
        wanted = (dts - SCR_LEAD) * 300
        scr = max(wanted, 0) if scr is None else max(scr + pack_ticks, wanted)
        pack[0:14] = pack_header(scr)
        stream += pack

    frame_count = len(aus)
    last_ticks = first_pts + FRAME_TICKS * frame_count
    header = bytearray(0x800)
    header[0:8] = b"PSMF" + version
    struct.pack_into(">II", header, 8, 0x800, len(stream))
    struct.pack_into(">I", header, 0x50, 46 + 16)
    header[0x54:0x5a] = first_pts.to_bytes(6, "big")
    header[0x5a:0x60] = last_ticks.to_bytes(6, "big")
    struct.pack_into(">II", header, 0x60, MUX_RATE, 90000)
    header[0x68], header[0x69] = 1, 1
    struct.pack_into(">I", header, 0x6a, 20 + 16)
    header[0x6e:0x74] = first_pts.to_bytes(6, "big")
    header[0x74:0x7a] = last_ticks.to_bytes(6, "big")
    struct.pack_into(">HIH", header, 0x7a, 1, 2 + 16, 1)
    entry = bytearray(16)
    entry[0], entry[1] = 0xe0, 0
    struct.pack_into(">H", entry, 2, 0x2000 | pstd_kb)
    entry[12], entry[13] = width // 16, height // 16
    header[0x82:0x92] = entry
    return bytes(header) + bytes(stream), len(aus)


def build_video(video_path, out_path, start, length, bitrate, quiet=False):
    with tempfile.TemporaryDirectory(prefix="supercow-xmb-") as tmp:
        tmp = pathlib.Path(tmp)
        es_path = tmp / "icon1.264"
        x264_params = ("ref=1:bframes=0:weightp=0:cabac=1:8x8dct=0:slices=1:"
                       "keyint=30:min-keyint=12:aud=1:repeat-headers=1:"
                       "nal-hrd=vbr:pic-struct=1:force-cfr=1:"
                       "vbv-maxrate=1000:vbv-bufsize=600:threads=1")
        run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-ss", "%.4f" % start, "-i", str(video_path), "-t", "%.4f" % length,
            "-an", "-vf", "fps=30000/1001,scale=144:80:flags=lanczos",
            "-c:v", "libx264", "-profile:v", "main", "-level:v", "2.1",
            "-preset", "medium", "-b:v", bitrate,
            "-maxrate", "1000k", "-bufsize", "600k",
            "-pix_fmt", "yuv420p", "-x264-params", x264_params,
            "-f", "h264", str(es_path),
        ], quiet=quiet)
        es = es_path.read_bytes()
        if not es:
            raise BuildError("ffmpeg created an empty H.264 stream")
        pmf, frames = mux_psmf(es, ICON0_SIZE[0], ICON0_SIZE[1],
                               vbv_kbit=600, version=b"0014")
        out_path.write_bytes(pmf)
        if not quiet:
            print("ICON1.PMF: %d frames, %d bytes" % (frames, len(pmf)))


# --------------------------------------------------------------------------
# ATRAC3 LP4 RIFF wrapper for SND0.AT3
# --------------------------------------------------------------------------
def ensure_atracdenc(arg_value, cache, quiet=False):
    if arg_value:
        path = pathlib.Path(arg_value)
        if not path.is_file():
            raise BuildError("--atracdenc path not found: %s" % path)
        return path
    env_value = os.environ.get("ATRACDENC")
    if env_value and pathlib.Path(env_value).is_file():
        return pathlib.Path(env_value)
    found = shutil.which("atracdenc")
    if found:
        return pathlib.Path(found)

    # Build atracdenc 0.2.3 once in the local cache.  GCC 13+ needs <cstdint>
    # force-included in some atracdenc 0.2.3 headers; -include cstdint is harmless
    # on older compilers.
    source_dir = cache / ("atracdenc-" + ATRACDENC_VERSION)
    build_dir = cache / ("atracdenc-" + ATRACDENC_VERSION + "-build")
    exe = build_dir / "src" / "atracdenc"
    if exe.is_file():
        return exe
    for tool in ("cmake", "g++", "make"):
        if not shutil.which(tool):
            raise BuildError(
                "atracdenc not found and cannot build it: %s is missing.\n"
                "Install atracdenc 0.2.3 (or cmake/g++/make + libsndfile), "
                "or pass --atracdenc /path/to/atracdenc." % tool)
    if not source_dir.is_dir():
        archive = download(ATRACDENC_URL, cache / ("atracdenc-" + ATRACDENC_VERSION + ".tar.xz"))
        print("extracting atracdenc %s..." % ATRACDENC_VERSION)
        with tarfile.open(archive, "r:xz") as tar:
            try:
                tar.extractall(cache, filter="data")
            except TypeError:
                tar.extractall(cache)
    print("building atracdenc %s (one-time, in %s)..." % (ATRACDENC_VERSION, build_dir))
    run(["cmake", "-S", str(source_dir), "-B", str(build_dir),
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS=-include cstdint"],
        quiet=quiet)
    jobs = str(os.cpu_count() or 2)
    run(["cmake", "--build", str(build_dir), "-j", jobs], quiet=quiet)
    if not exe.is_file():
        raise BuildError("atracdenc build finished without %s" % exe)
    return exe


def build_sound(audio_path, out_path, atracdenc, start, length, quiet=False):
    with tempfile.TemporaryDirectory(prefix="supercow-xmb-snd-") as tmp:
        tmp = pathlib.Path(tmp)
        wav_path = tmp / "snd.wav"
        oma_path = tmp / "snd.oma"
        run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-ss", "%.5f" % start, "-i", str(audio_path), "-t", "%.5f" % length,
            "-vn", "-ac", "2", "-ar", str(ATRAC3_SAMPLE_RATE),
            "-c:a", "pcm_s16le", str(wav_path),
        ], quiet=quiet)
        with wave.open(str(wav_path), "rb") as wav:
            samples = wav.getnframes()
        run([str(atracdenc), "-e", "atrac3_lp4", "-i", str(wav_path),
             "-o", str(oma_path)], quiet=quiet)
        oma = oma_path.read_bytes()
        # atracdenc 0.2.3 writes a 96-byte EA3 header followed by 192-byte LP4
        # frames; find a valid frame start defensively.
        data = None
        for offset in range(0, min(len(oma), 1024) + 1):
            if oma[offset:offset + 1] == b"\xa3" and (len(oma) - offset) % ATRAC3_BLOCK == 0:
                data = oma[offset:]
                break
        if not data:
            raise BuildError("could not find ATRAC3 frame data in %s" % oma_path)

        fact = struct.pack("<II", samples, ATRAC3_DELAY)
        smpl_head = struct.pack("<9I", 0, 0, 22676, 60, 0, 0, 0, 1, 24)
        loop = struct.pack("<6I", 0, 0, ATRAC3_DELAY,
                           ATRAC3_DELAY + samples - 1, 0, 0)
        smpl = smpl_head + loop
        chunks = [
            (b"fmt ", ATRAC3_FMT),
            (b"fact", fact),
            (b"smpl", smpl),
            (b"data", data),
        ]
        body = bytearray()
        for cid, payload in chunks:
            body += cid + struct.pack("<I", len(payload)) + payload
            if len(payload) & 1:
                body += b"\x00"
        riff = b"RIFF" + struct.pack("<I", 4 + len(body)) + b"WAVE" + bytes(body)
        out_path.write_bytes(riff)
        if not quiet:
            print("SND0.AT3: %d source samples, %d bytes" % (samples, len(riff)))


def main():
    parser = argparse.ArgumentParser(
        description="Download Supercow's Steam page artwork/trailer and build port/xmb/ PSP assets.")
    parser.add_argument("--appid", type=int, default=APPID,
                        help="Steam app id (default %d = Supercow)" % APPID)
    parser.add_argument("--output", type=pathlib.Path, default=ROOT / "port" / "xmb",
                        help="output directory (default port/xmb)")
    parser.add_argument("--cache", type=pathlib.Path, default=ROOT / "tools" / ".cache" / "xmb",
                        help="download/build cache (default tools/.cache/xmb)")
    parser.add_argument("--clip-start", type=float, default=20.25,
                        help="trailer start time in seconds (default 20.25)")
    parser.add_argument("--video-length", type=float, default=5.8,
                        help="animated icon duration in seconds (default 5.8)")
    parser.add_argument("--audio-length", type=float, default=6.0,
                        help="SND0 music duration in seconds (default 6.0)")
    parser.add_argument("--video-bitrate", default="450k",
                        help="H.264 video bitrate (default 450k)")
    parser.add_argument("--atracdenc", default=None,
                        help="path to atracdenc executable (or set $ATRACDENC)")
    parser.add_argument("--images-only", action="store_true",
                        help="only build ICON0/PIC0/PIC1")
    parser.add_argument("--skip-video", action="store_true")
    parser.add_argument("--skip-sound", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    output = args.output.resolve()
    cache = args.cache.resolve()
    output.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    quiet = args.quiet

    try:
        details = steam_details(args.appid, cache)
        print("Steam app %d: %s" % (args.appid, details.get("name", "?")))
        build_images(details, cache, output, quiet)
        if args.images_only:
            return 0
        movies = details.get("movies") or []
        if not movies:
            raise BuildError("Steam app %d has no trailer movies" % args.appid)
        movie = next((m for m in movies if m.get("highlight")), movies[0])
        mpd_url = movie.get("dash_h264")
        if not mpd_url:
            raise BuildError("Steam trailer has no dash_h264 manifest")
        video_path, audio_path = fetch_dash_tracks(
            mpd_url, cache, args.clip_start,
            max(args.video_length, args.audio_length), quiet)
        if not args.skip_video:
            build_video(video_path, output / "ICON1.PMF", args.clip_start,
                        args.video_length, args.video_bitrate, quiet)
        if not args.skip_sound:
            atracdenc = ensure_atracdenc(args.atracdenc, cache, quiet)
            # The trailer audio is aligned about 30 ms before the video frames.
            build_sound(audio_path, output / "SND0.AT3", atracdenc,
                        max(0.0, args.clip_start - 0.026),
                        args.audio_length, quiet)
        total = 0
        for name in ("ICON0.PNG", "ICON1.PMF", "PIC0.PNG", "PIC1.PNG", "SND0.AT3"):
            path = output / name
            if path.is_file():
                size = path.stat().st_size
                total += size
                print("  %-10s %8d bytes" % (name, size))
        print("XMB assets written to %s (total %d bytes)" % (output, total))
        return 0
    except (BuildError, OSError, ValueError) as exc:
        print("build_xmb: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
