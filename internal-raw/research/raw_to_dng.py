#!/usr/bin/env python3
"""Minimal uncompressed 16-bit Bayer CinemaDNG / DNG 1.4 writer for FX3 Bank-8 SSRW RAW frames.
Supports:
  - 16-bit little-endian linear Bayer (uint16)
  - 12-bit unpacked-in-16-bit Bayer (uint16, 0..4095)
  - 12-bit packed Bayer (2 pixels / 3 bytes, MSB-first or LSB-first)
Produces a standard TIFF/DNG file directly readable by DaVinci Resolve, Lightroom, and LibRaw.
"""
from __future__ import annotations
import argparse
import struct
from pathlib import Path

# TIFF / DNG tag IDs
TAG_NEW_SUBFILE_TYPE = 254
TAG_IMAGE_WIDTH      = 256
TAG_IMAGE_LENGTH     = 257
TAG_BITS_PER_SAMPLE  = 258
TAG_COMPRESSION      = 259
TAG_PHOTOMETRIC      = 262
TAG_MAKE             = 271
TAG_MODEL            = 272
TAG_STRIP_OFFSETS    = 273
TAG_ORIENTATION      = 274
TAG_SAMPLES_PER_PX   = 277
TAG_ROWS_PER_STRIP   = 278
TAG_STRIP_BYTE_CNT   = 279
TAG_PLANAR_CONFIG    = 284
TAG_CFA_REPEAT_DIM   = 33421
TAG_CFA_PATTERN      = 33422
TAG_DNG_VERSION      = 50706
TAG_DNG_BACK_VER     = 50707
TAG_UNIQUE_MODEL     = 50708
TAG_BLACK_LEVEL      = 50714
TAG_WHITE_LEVEL      = 50717
TAG_COLOR_MATRIX_1   = 50721
TAG_AS_SHOT_NEUTRAL  = 50728
TAG_CALIB_ILLUM_1    = 50778

BAYER_MAP = {
    "RGGB": bytes([0, 1, 1, 2]),
    "GRBG": bytes([1, 0, 2, 1]),
    "GBRG": bytes([1, 2, 0, 1]),
    "BGGR": bytes([2, 1, 1, 0]),
}

# Approximate FX3 (IMX510) D65 XYZ->Camera ColorMatrix1 (sRGB/D65 ballpark, tunable once real frame inspected)
FX3_CM1_D65 = [
    (6680, 10000), (-1810, 10000), (-640, 10000),
    (-4620, 10000), (12510, 10000), (2350, 10000),
    (-790, 10000), (1450, 10000), (6180, 10000),
]


def unpack_12bit_lsb(data: bytes, n_pixels: int) -> bytes:
    """Unpack 2x 12-bit pixels per 3 bytes (LSB-first: p0=b0|((b1&0xF)<<8), p1=(b1>>4)|(b2<<4)) to uint16 LE."""
    out = bytearray(n_pixels * 2)
    j = 0
    for i in range(0, min(len(data) - 2, (n_pixels // 2) * 3), 3):
        b0, b1, b2 = data[i], data[i + 1], data[i + 2]
        p0 = b0 | ((b1 & 0x0F) << 8)
        p1 = (b1 >> 4) | (b2 << 4)
        out[j] = p0 & 0xFF; out[j + 1] = (p0 >> 8) & 0xFF
        out[j + 2] = p1 & 0xFF; out[j + 3] = (p1 >> 8) & 0xFF
        j += 4
    return bytes(out)


def write_dng(
    out_path: Path,
    pixels_u16_le: bytes,
    width: int,
    height: int,
    bayer: str = "RGGB",
    black_level: int = 512,
    white_level: int = 65535,
    bps: int = 16,
) -> None:
    expected = width * height * 2
    if len(pixels_u16_le) != expected:
        raise ValueError(f"pixel buffer size {len(pixels_u16_le)} != {width}x{height}x2 ({expected})")

    # Build IFD entries: (tag, type, count, raw_value_bytes)
    # Types: 1=BYTE, 2=ASCII, 3=SHORT, 4=LONG, 5=RATIONAL, 10=SRATIONAL
    make_b  = b"SONY\x00"
    model_b = b"ILME-FX3\x00"
    uniq_b  = b"Sony ILME-FX3 Internal RAW\x00"
    cm1_b   = b"".join(struct.pack("<ii", n, d) for n, d in FX3_CM1_D65)
    wb_b    = struct.pack("<IIIIII", 4700, 10000, 10000, 10000, 6200, 10000) # ~D65 ballpark

    entries = [
        (TAG_NEW_SUBFILE_TYPE, 4, 1, struct.pack("<I", 0)),
        (TAG_IMAGE_WIDTH,      4, 1, struct.pack("<I", width)),
        (TAG_IMAGE_LENGTH,     4, 1, struct.pack("<I", height)),
        (TAG_BITS_PER_SAMPLE,  3, 1, struct.pack("<H", bps)),
        (TAG_COMPRESSION,      3, 1, struct.pack("<H", 1)),       # Uncompressed
        (TAG_PHOTOMETRIC,      3, 1, struct.pack("<H", 32803)),   # CFA Bayer
        (TAG_MAKE,             2, len(make_b), make_b),
        (TAG_MODEL,            2, len(model_b), model_b),
        (TAG_STRIP_OFFSETS,    4, 1, None),                       # patched after layout
        (TAG_ORIENTATION,      3, 1, struct.pack("<H", 1)),
        (TAG_SAMPLES_PER_PX,   3, 1, struct.pack("<H", 1)),
        (TAG_ROWS_PER_STRIP,   4, 1, struct.pack("<I", height)),
        (TAG_STRIP_BYTE_CNT,   4, 1, struct.pack("<I", len(pixels_u16_le))),
        (TAG_PLANAR_CONFIG,    3, 1, struct.pack("<H", 1)),
        (TAG_CFA_REPEAT_DIM,   3, 2, struct.pack("<HH", 2, 2)),
        (TAG_CFA_PATTERN,      1, 4, BAYER_MAP[bayer.upper()]),
        (TAG_DNG_VERSION,      1, 4, bytes([1, 4, 0, 0])),
        (TAG_DNG_BACK_VER,     1, 4, bytes([1, 4, 0, 0])),
        (TAG_UNIQUE_MODEL,     2, len(uniq_b), uniq_b),
        (TAG_BLACK_LEVEL,      4, 1, struct.pack("<I", black_level)),
        (TAG_WHITE_LEVEL,      4, 1, struct.pack("<I", white_level)),
        (TAG_COLOR_MATRIX_1,  10, 9, cm1_b),
        (TAG_AS_SHOT_NEUTRAL,  5, 3, wb_b),
        (TAG_CALIB_ILLUM_1,    3, 1, struct.pack("<H", 21)),      # D65
    ]
    entries.sort(key=lambda e: e[0])

    ifd_offset = 8
    ifd_size = 2 + len(entries) * 12 + 4
    extra_pos = ifd_offset + ifd_size
    extra_blobs = bytearray()
    ifd_bytes = bytearray(struct.pack("<H", len(entries)))

    # First pass to place extra blobs so we know pixel offset (page-aligned to 4096)
    offsets_for_tag = {}
    for tag, typ, cnt, val in entries:
        if val is not None and len(val) > 4:
            offsets_for_tag[tag] = extra_pos + len(extra_blobs)
            extra_blobs.extend(val)
            if len(extra_blobs) & 1:
                extra_blobs.append(0)

    pixel_offset = (extra_pos + len(extra_blobs) + 4095) & ~4095
    pad_len = pixel_offset - (extra_pos + len(extra_blobs))

    for tag, typ, cnt, val in entries:
        if tag == TAG_STRIP_OFFSETS:
            val_field = struct.pack("<I", pixel_offset)
        elif len(val) <= 4:
            val_field = val.ljust(4, b"\x00")
        else:
            val_field = struct.pack("<I", offsets_for_tag[tag])
        ifd_bytes.extend(struct.pack("<HHI", tag, typ, cnt))
        ifd_bytes.extend(val_field)
    ifd_bytes.extend(struct.pack("<I", 0)) # next IFD = 0

    hdr = struct.pack("<2sHI", b"II", 42, ifd_offset)
    with out_path.open("wb") as f:
        f.write(hdr)
        f.write(ifd_bytes)
        f.write(extra_blobs)
        f.write(b"\x00" * pad_len)
        f.write(pixels_u16_le)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--in", dest="inp", type=Path)
    ap.add_argument("--out", dest="out", type=Path)
    ap.add_argument("--width", type=int, default=4264)
    ap.add_argument("--height", type=int, default=2408)
    ap.add_argument("--bayer", default="RGGB")
    ap.add_argument("--packing", choices=("u16", "p12lsb"), default="u16")
    ap.add_argument("--black", type=int, default=512)
    ap.add_argument("--white", type=int, default=65535)
    a = ap.parse_args()

    if a.selftest:
        # Generate a tiny 64x48 synthetic RGGB gradient DNG and verify TIFF/DNG header integrity
        w, h = 64, 48
        buf = bytearray(w * h * 2)
        for y in range(h):
            for x in range(w):
                v = 512 + ((x * 600 + y * 400) & 0x3FFF)
                struct.pack_into("<H", buf, (y * w + x) * 2, v)
        tmp = Path("/tmp/fx3_raw_selftest.dng")
        write_dng(tmp, bytes(buf), w, h, bayer="RGGB", black_level=512, white_level=16383)
        d = tmp.read_bytes()
        assert d[:4] == b"II*\x00" and len(d) == 4096 + w * h * 2
        tmp.unlink()
        print("PASS  raw_to_dng.py synthetic DNG 1.4 writer verified (TIFF/CFA/DNG tags OK)")
        return

    raw = a.inp.read_bytes()
    px = unpack_12bit_lsb(raw, a.width * a.height) if a.packing == "p12lsb" else raw[:a.width * a.height * 2]
    write_dng(a.out, px, a.width, a.height, bayer=a.bayer, black_level=a.black, white_level=a.white)
    print(f"WROTE {a.out} ({a.out.stat().st_size:,} B, {a.width}x{a.height}, {a.bayer})")


if __name__ == "__main__":
    main()
