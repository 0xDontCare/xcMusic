#!/usr/bin/env python3
"""
Generates a multi-resolution Windows 7+ .ico file (16x16, 32x32, 48x48 32-bit BGRA DIBs
+ 256x256 PNG frame) directly from assets/icons/xcmusic.png with zero external dependencies.
"""
import math
import os
import struct
import zlib

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
SRC_PNG = os.path.join(REPO_ROOT, "assets", "icons", "xcmusic.png")
DST_ICO = os.path.join(REPO_ROOT, "assets", "icons", "xcmusic.ico")


def paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgba(png_bytes: bytes):
    assert png_bytes[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    w = h = 0
    idat_chunks = []
    while pos < len(png_bytes):
        length = struct.unpack_from(">I", png_bytes, pos)[0]
        ctype = png_bytes[pos + 4 : pos + 8]
        cdata = png_bytes[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bit_depth, color_type, _, _, _ = struct.unpack(">IIBBBBB", cdata)
            assert bit_depth == 8 and color_type == 6, f"Expected 8-bit RGBA PNG, got depth={bit_depth} type={color_type}"
        elif ctype == b"IDAT":
            idat_chunks.append(cdata)
        elif ctype == b"IEND":
            break
    raw = zlib.decompress(b"".join(idat_chunks))
    bpp = 4
    stride = w * bpp
    out = bytearray(w * h * bpp)
    prev_row = bytearray(stride)
    idx = 0
    for y in range(h):
        ftype = raw[idx]
        idx += 1
        cur = bytearray(raw[idx : idx + stride])
        idx += stride
        if ftype == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev_row[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((left + prev_row[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                up = prev_row[i]
                up_left = prev_row[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + paeth(left, up, up_left)) & 0xFF
        out[y * stride : (y + 1) * stride] = cur
        prev_row = cur
    return w, h, bytes(out)


def downsample_box_rgba(src_w: int, src_h: int, rgba: bytes, dst_sz: int) -> bytes:
    out = bytearray(dst_sz * dst_sz * 4)
    step_x = src_w / dst_sz
    step_y = src_h / dst_sz
    for dy in range(dst_sz):
        sy0 = dy * step_y
        sy1 = min(float(src_h), sy0 + step_y)
        ys = max(0, int(math.floor(sy0)))
        ye = min(src_h - 1, int(math.ceil(sy1)) - 1)
        for dx in range(dst_sz):
            sx0 = dx * step_x
            sx1 = min(float(src_w), sx0 + step_x)
            xs = max(0, int(math.floor(sx0)))
            xe = min(src_w - 1, int(math.ceil(sx1)) - 1)
            ar = ag = ab = aa = tw = 0.0
            for sy in range(ys, ye + 1):
                wy = max(0.0, min(sy + 1.0, sy1) - max(float(sy), sy0))
                if wy <= 0.0:
                    continue
                for sx in range(xs, xe + 1):
                    wx = max(0.0, min(sx + 1.0, sx1) - max(float(sx), sx0))
                    wt = wx * wy
                    if wt <= 0.0:
                        continue
                    off = (sy * src_w + sx) * 4
                    a = rgba[off + 3]
                    # Premultiplied alpha weighting keeps anti-aliased edges crisp
                    aw = wt * (a / 255.0)
                    ar += aw * rgba[off + 0]
                    ag += aw * rgba[off + 1]
                    ab += aw * rgba[off + 2]
                    aa += wt * a
                    tw += wt
            doff = (dy * dst_sz + dx) * 4
            if tw > 0.0 and aa > 0.5:
                final_a = min(255, max(0, int(round(aa / tw))))
                denom = aa / 255.0
                out[doff + 0] = min(255, max(0, int(round(ar / denom))))
                out[doff + 1] = min(255, max(0, int(round(ag / denom))))
                out[doff + 2] = min(255, max(0, int(round(ab / denom))))
                out[doff + 3] = final_a
    return bytes(out)


def make_ico_dib_frame(sz: int, rgba: bytes) -> bytes:
    # BITMAPINFOHEADER with height = 2 * sz (XOR color + 1bpp AND mask)
    bih = struct.pack("<IIIHHIIIIII", 40, sz, sz * 2, 1, 32, 0, sz * sz * 4, 0, 0, 0, 0)
    xor_bgra = bytearray(sz * sz * 4)
    mask_stride = ((sz + 31) // 32) * 4
    and_mask = bytearray(mask_stride * sz)
    for y in range(sz):
        src_y = sz - 1 - y  # Bottom-up DIB
        for x in range(sz):
            soff = (src_y * sz + x) * 4
            doff = (y * sz + x) * 4
            r, g, b, a = rgba[soff : soff + 4]
            xor_bgra[doff : doff + 4] = bytes((b, g, r, a))
            if a == 0:
                and_mask[y * mask_stride + (x >> 3)] |= 0x80 >> (x & 7)
    return bih + bytes(xor_bgra) + bytes(and_mask)


def main():
    with open(SRC_PNG, "rb") as f:
        png_bytes = f.read()
    w, h, rgba = decode_png_rgba(png_bytes)

    entries = []
    for sz in (16, 32, 48):
        scaled = downsample_box_rgba(w, h, rgba, sz)
        entries.append((sz, sz, make_ico_dib_frame(sz, scaled)))
    entries.append((0, 0, png_bytes))  # 0,0 denotes 256x256 PNG frame in ICO spec

    header = struct.pack("<HHH", 0, 1, len(entries))
    dir_entries = bytearray()
    payload = bytearray()
    offset = 6 + 16 * len(entries)
    for ew, eh, blob in entries:
        dir_entries += struct.pack("<BBBBHHII", ew, eh, 0, 0, 1, 32, len(blob), offset)
        payload += blob
        offset += len(blob)

    with open(DST_ICO, "wb") as f:
        f.write(header + dir_entries + payload)
    print(f"[gen_win_icon] Generated {DST_ICO} ({os.path.getsize(DST_ICO)} bytes, {len(entries)} frames)")


if __name__ == "__main__":
    main()
