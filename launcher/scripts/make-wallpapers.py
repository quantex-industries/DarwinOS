#!/usr/bin/env python3
"""Regenerate Darwin's wallpaper assets (launcher/assets/wallpapers).

Per wallpaper NN_name this writes:
  NN_name.bmp            240x432 24-bit reference image (not installed)
  NN_name_01..06.bmp     six 240x72 strips; hb_bmp_load_to has a 64 KiB file limit
  thumb_NN_name.bmp      52x94 picker thumbnail
  NN_name_depth.bin      optional lock-screen depth mask (see DEPTH FILE below)

Image pipeline: clean cover crop of the source (never letterboxed or stretched,
never touching the white gutters of the 2x2 source sheet), Lanczos downsample,
light unsharp mask, then Floyd-Steinberg dithering onto the RGB565 grid. Darwin
stores wallpapers as RGB565 by truncating each byte, so a smooth 24-bit sky
would band; pre-dithered values (written as 565 expanded back to 8 bits)
survive that truncation exactly and also look right if the decoder keeps 24 bits.

Abstract wallpapers (blob gradients, layered ridges) are generated here at 4x
and downsampled; they are original artwork.

DEPTH FILE (little-endian):
  0  char[4] "DDP1"
  4  u16 clock_y   top of the lock clock label (default layout uses 68)
  6  u16 x, 8 u16 y, 10 u16 w, 12 u16 h   band rectangle in wallpaper pixels
  14 u16 reserved (0)
  16 u8 alpha[w*h]  foreground coverage, row-major (255 = subject in front)
At runtime Darwin copies the decoded wallpaper pixels of that rectangle into an
image with this alpha and draws it over the clock, so the subject (mountains,
trees) occludes the lower part of the digits like the iOS 16 depth effect.

Usage:  py -3.12 launcher/scripts/make-wallpapers.py [--src DIR] [--preview DIR]
"""
from __future__ import annotations

import argparse
import re
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "assets" / "wallpapers"
FONTS_H = ROOT / "source" / "apps" / "home" / "home_fonts.h"
W, H = 240, 432
STRIPS = 6
THUMB_W, THUMB_H = 52, 94
CLOCK_Y_DEFAULT = 68
CLOCK_LINE_H = 55
CLOCK_X0, CLOCK_X1 = 16, 224        # widest clock ("10:08") plus margin
SS = 4                              # supersampling for generated art

# ----------------------------------------------------------------------------
# helpers
# ----------------------------------------------------------------------------

def to_f(img: Image.Image) -> np.ndarray:
    return np.asarray(img.convert("RGB"), dtype=np.float64) / 255.0


def from_f(a: np.ndarray) -> Image.Image:
    return Image.fromarray(np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")


def cover_resize(img: Image.Image, box, out_w=W, out_h=H) -> Image.Image:
    """Crop `box` (x0, y0, x1, y1), trimmed to the output aspect around its
    centre, then Lanczos-resize. Never pads and never stretches."""
    x0, y0, x1, y1 = box
    bw, bh = x1 - x0, y1 - y0
    target = out_w / out_h
    if bw / bh > target:
        nw = bh * target
        x0 += (bw - nw) / 2
        bw = nw
    else:
        nh = bw / target
        y0 += (bh - nh) / 2
        bh = nh
    return img.resize((out_w, out_h), Image.LANCZOS, box=(x0, y0, x0 + bw, y0 + bh), reducing_gap=3.0)


def crop_box_to_aspect(box, aspect=W / H):
    x0, y0, x1, y1 = box
    bw, bh = x1 - x0, y1 - y0
    if bw / bh > aspect:
        nw = bh * aspect
        return (x0 + (bw - nw) / 2, y0, x0 + (bw + nw) / 2, y1)
    nh = bw / aspect
    return (x0, y0 + (bh - nh) / 2, x1, y0 + (bh + nh) / 2)


def dither565(a: np.ndarray) -> np.ndarray:
    """Serpentine Floyd-Steinberg onto the RGB565 grid; returns uint8 RGB whose
    values are 565 levels expanded to 8 bits ((v << 3) | (v >> 2) etc.)."""
    h, w, _ = a.shape
    out = np.zeros((h, w, 3), np.uint8)
    for ch, bits in enumerate((5, 6, 5)):
        top = (1 << bits) - 1
        expand = [((v << (8 - bits)) | (v >> (2 * bits - 8))) for v in range(top + 1)]
        buf = (np.clip(a[..., ch], 0.0, 1.0) * 255.0).tolist()
        res = [[0] * w for _ in range(h)]
        for y in range(h):
            row = buf[y]
            nxt = buf[y + 1] if y + 1 < h else None
            rres = res[y]
            if y % 2 == 0:
                xs, d = range(w), 1
            else:
                xs, d = range(w - 1, -1, -1), -1
            for x in xs:
                old = row[x]
                q = int(old * top / 255.0 + 0.5)
                q = 0 if q < 0 else (top if q > top else q)
                new = expand[q]
                rres[x] = new
                err = old - new
                xd = x + d
                if 0 <= xd < w:
                    row[xd] += err * 0.4375
                if nxt is not None:
                    xm = x - d
                    if 0 <= xm < w:
                        nxt[xm] += err * 0.1875
                    nxt[x] += err * 0.3125
                    if 0 <= xd < w:
                        nxt[xd] += err * 0.0625
        out[..., ch] = np.array(res, np.uint8)
    return out


def write_bmp(path: Path, rgb: np.ndarray) -> None:
    """24-bit BI_RGB, bottom-up, 54-byte header (what hb_bmp_load_to expects)."""
    h, w, _ = rgb.shape
    stride = (w * 3 + 3) & ~3
    pixels = bytearray()
    pad = bytes(stride - w * 3)
    for y in range(h - 1, -1, -1):
        pixels += rgb[y, :, ::-1].tobytes() + pad
    header = struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    path.write_bytes(header + info + bytes(pixels))


def unsharp(img: Image.Image, radius=0.7, percent=45, threshold=1) -> Image.Image:
    return img.filter(ImageFilter.UnsharpMask(radius=radius, percent=percent, threshold=threshold))


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3 - 2 * t)


def hexc(s: str) -> np.ndarray:
    s = s.lstrip("#")
    return np.array([int(s[i:i + 2], 16) for i in (0, 2, 4)], np.float64) / 255.0


def srgb_to_lin(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def lin_to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)


def downsample(a: np.ndarray, w=W, h=H) -> np.ndarray:
    """High-quality downsample of a float RGB (or single channel) array."""
    if a.ndim == 2:
        im = Image.fromarray(a.astype(np.float32), "F")
        return np.asarray(im.resize((w, h), Image.LANCZOS, reducing_gap=3.0), np.float64)
    chans = [np.asarray(Image.fromarray(a[..., i].astype(np.float32), "F")
                        .resize((w, h), Image.LANCZOS, reducing_gap=3.0), np.float64) for i in range(3)]
    return np.stack(chans, -1)


def fractal_1d(n: int, rng: np.random.Generator, octaves=7, base_period=0.9, gain=0.52) -> np.ndarray:
    """Smooth 1D fractal noise in [-1, 1]-ish over n samples (x in 0..1)."""
    x = np.linspace(0, 1, n)
    out = np.zeros(n)
    amp, period = 1.0, base_period
    for _ in range(octaves):
        k = int(np.ceil(1 / period)) + 3
        knots = rng.uniform(-1, 1, k)
        pos = x / period + rng.uniform(0, 1)
        i = np.floor(pos).astype(int)
        t = pos - i
        t = t * t * (3 - 2 * t)
        out += amp * (knots[i % k] * (1 - t) + knots[(i + 1) % k] * t)
        amp *= gain
        period *= 0.5
    return out


# ----------------------------------------------------------------------------
# clock glyphs (parsed from home_fonts.h so coverage maths matches the device)
# ----------------------------------------------------------------------------

def load_clock_font():
    src = FONTS_H.read_text(encoding="utf-8")
    bm = src.split("darwin_font_clock_glyph_bitmap[] = {", 1)[1].split("};", 1)[0]
    data = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{1,2})\b", bm))
    dsc = src.split("darwin_font_clock_glyph_dsc[] = {", 1)[1].split("};", 1)[0]
    glyphs = [tuple(int(v) for v in m) for m in re.findall(
        r"\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), \.ofs_x = (-?\d+), \.ofs_y = (-?\d+)", dsc)]
    # cmap: 0x2D '-' then 0x30..0x3A ('0'..':') -> glyph ids 1..12
    chars = "-0123456789:"
    font = {}
    for gid, ch in enumerate(chars, start=1):
        bi, adv, bw, bh, ox, oy = glyphs[gid]
        px = np.zeros(bw * bh, np.float64)
        for i in range(bw * bh):
            byte = data[bi + i // 2]
            px[i] = ((byte >> 4) if i % 2 == 0 else (byte & 0xF)) / 15.0
        font[ch] = (adv / 16.0, bw, bh, ox, oy, px.reshape(bh, bw) if bw else px)
    return font


def clock_alpha(font, text: str, clock_y: int, letter_space=-2) -> np.ndarray:
    """Alpha of the lock clock label (centred, 240 wide) in wallpaper coords."""
    a = np.zeros((H, W))
    width = sum(font[c][0] for c in text) + letter_space * (len(text) - 1)
    x = (W - width) / 2.0
    baseline = clock_y + CLOCK_LINE_H - 1
    for c in text:
        adv, bw, bh, ox, oy, px = font[c]
        if bw:
            gx = int(round(x)) + ox
            gy = baseline - (bh + oy)
            ys, xs = slice(max(gy, 0), min(gy + bh, H)), slice(max(gx, 0), min(gx + bw, W))
            a[ys, xs] = np.maximum(a[ys, xs], px[ys.start - gy:ys.stop - gy, xs.start - gx:xs.stop - gx])
        x += adv + letter_space
    return a


CLOCK_SAMPLES = ("9:41", "12:58", "10:08", "4:27", "11:11")


def occlusion(font, mask: np.ndarray, clock_y: int):
    """(mean, worst) fraction of clock ink hidden by the foreground mask."""
    fr = []
    for t in CLOCK_SAMPLES:
        ca = clock_alpha(font, t, clock_y)
        fr.append(float((ca * mask).sum() / max(ca.sum(), 1e-6)))
    return float(np.mean(fr)), float(np.max(fr))


# ----------------------------------------------------------------------------
# sources
# ----------------------------------------------------------------------------

SHEET = "Four Nature and Abstract Wallpapers.png"
# Clean cells of the 2x2 sheet: the white gutters are rows 835-841 and columns
# 465-472, plus a 1-2 px white frame. Every box stays 2 px clear of them.
CELL = {"TL": (4, 4, 463, 833), "TR": (475, 4, 934, 833), "BL": (4, 844, 463, 1673), "BR": (475, 844, 934, 1673)}


def ridge_mask_from_classifier(crop: np.ndarray, is_sky, y_from=0, run=5, smooth=3) -> np.ndarray:
    """Foreground = everything below the first sustained non-sky run in each
    column (mountains / trees seen against the sky)."""
    h, w, _ = crop.shape
    sky = is_sky(crop)
    ridge = np.full(w, h, np.float64)
    for x in range(w):
        col = ~sky[y_from:, x]
        cnt = 0
        for y, v in enumerate(col):
            cnt = cnt + 1 if v else 0
            if cnt >= run:
                ridge[x] = y_from + y - run + 1
                break
    if smooth > 1:
        from scipy.ndimage import median_filter
        ridge = median_filter(ridge, size=smooth, mode="nearest")
    yy = np.arange(h)[:, None]
    return (yy >= ridge[None, :]).astype(np.float64)


def photo_wall(src_dir: Path, spec):
    img = Image.open(src_dir / spec["file"]).convert("RGB")
    box = crop_box_to_aspect(spec["box"])
    out = img.resize((W, H), Image.LANCZOS, box=box, reducing_gap=3.0)
    out = unsharp(out, *spec.get("sharpen", (0.7, 45, 1)))
    rgb = to_f(out)
    mask = None
    if spec.get("sky"):
        # classify at 2x output resolution for an anti-aliased edge
        hi = img.resize((W * 2, H * 2), Image.LANCZOS, box=box, reducing_gap=3.0)
        hi = to_f(hi.filter(ImageFilter.GaussianBlur(0.8)))
        m = ridge_mask_from_classifier(hi, spec["sky"], **spec.get("ridge", {}))
        mask = downsample(m)
    elif spec.get("fg"):
        # soft matte for abstract art (glass ribbons, light rays): 0..1 alpha
        hi = to_f(img.resize((W * 2, H * 2), Image.LANCZOS, box=box, reducing_gap=3.0))
        mask = np.clip(downsample(spec["fg"](hi)), 0.0, 1.0)
    return rgb, mask


# ---- per-photo sky classifiers (tuned by eye on the crops) -----------------

def sky_alpine(c):
    # Sunrise sky and lit clouds are clearly warmer than the blue-grey rock
    # and white snow; the sun bloom is excluded separately (it sits below the
    # clock band in this crop).
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    return ((r - b) > 0.07) | ((r > 0.93) & (g > 0.80))


def sky_forest(c):
    # Bright orange haze sky vs. the darker forested ridge.
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    return (0.299 * r + 0.587 * g + 0.114 * b) > 0.50


def sky_summit(c):
    # Flat mid-grey night sky; the mountain is lit snow (bright) or rock (black).
    lum = c.mean(-1)
    return (lum > 0.13) & (lum < 0.33)


# ---- foreground mattes for the abstract photos ------------------------------

def fg_glass_on_dark(c):
    # Iridescent glass on a near-black field: the ribbon is everything lit.
    return smoothstep(0.34, 0.62, c.max(-1))   # above the grey haze behind the glass


def fg_ribbon_on_gradient(c):
    # Glass ribbon over a smooth vertical pastel gradient: distance from each
    # row's background colour (the row median) picks the ribbon out.
    from scipy.ndimage import gaussian_filter
    bg = np.median(c, axis=1, keepdims=True)
    d = np.abs(c - bg).sum(-1)
    return gaussian_filter(smoothstep(0.05, 0.16, d), 1.0)


def fg_light_rays(c):
    # Underwater: the sun shafts and surface glints sit in front of the clock,
    # as if it were seen through the water. Partial by design.
    lum = 0.299 * c[..., 0] + 0.587 * c[..., 1] + 0.114 * c[..., 2]
    return 0.85 * smoothstep(0.38, 0.80, lum)


# ----------------------------------------------------------------------------
# generated art
# ----------------------------------------------------------------------------

def grid(ss=SS):
    h, w = H * ss, W * ss
    y, x = np.mgrid[0:h, 0:w]
    return x / (w - 1), y / (h - 1)          # 0..1 each, aspect W/H


def blobs_wall(base_top, base_bottom, blobs, warp=0.06, seed=1, vignette=0.0, grain=0.0, fg_blob=None):
    """iOS-style soft multi-blob gradient, mixed in linear light."""
    rng = np.random.default_rng(seed)
    x, y = grid()
    ax = W / H
    # gentle domain warp for organic, non-circular shapes
    wx = x + warp * (np.sin(6.1 * y + rng.uniform(0, 6)) + 0.6 * np.sin(11.3 * y + 3.1 * x + rng.uniform(0, 6)))
    wy = y + warp * (np.sin(5.3 * x + rng.uniform(0, 6)) + 0.6 * np.sin(9.7 * x + 2.3 * y + rng.uniform(0, 6)))
    t = smoothstep(0, 1, y)[..., None]
    col = srgb_to_lin(hexc(base_top)) * (1 - t) + srgb_to_lin(hexc(base_bottom)) * t
    # blobs are composited back to front ("over"), radii in screen heights
    fg = None
    for i, (cx, cy, rx, ry, color, strength) in enumerate(blobs):
        d = np.sqrt(((wx - cx) * ax / rx) ** 2 + ((wy - cy) / ry) ** 2)
        a = (strength * (1 - smoothstep(0.0, 1.0, d)) ** 1.4)[..., None]
        col = col * (1 - a) + srgb_to_lin(hexc(color)) * a
        if fg is not None:
            fg = fg * (1 - a[..., 0])          # later blobs cover the foreground one
        if fg_blob == i:
            fg = smoothstep(0.25, 0.75, a[..., 0] / max(strength, 1e-6))
    if vignette:
        r2 = ((x - 0.5) * 1.2) ** 2 + ((y - 0.5)) ** 2
        col *= (1 - vignette * smoothstep(0.15, 0.6, r2))[..., None]
    out = lin_to_srgb(col)
    return downsample(out), (downsample(fg) if fg is not None else None)


def ridges_wall(sky_stops, layers, seed=7, stars=0, sun=None, mist=0.0):
    """Layered mountain ridges (back to front) over a sky gradient. Returns
    the image and an exact foreground mask (union of all ridges)."""
    rng = np.random.default_rng(seed)
    hh, ww = H * SS, W * SS
    x, y = grid()
    # sky: piecewise gradient in linear light
    col = np.zeros((hh, ww, 3))
    stops = [(p, srgb_to_lin(hexc(c))) for p, c in sky_stops]
    for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
        t = np.clip((y - p0) / (p1 - p0), 0, 1)[..., None]
        sel = ((y >= p0) & (y <= p1))[..., None]
        col = np.where(sel, c0 * (1 - t) + c1 * t, col)
    if sun:
        sx, sy, sr, scol, glow = sun
        d = np.sqrt(((x - sx) * W / H) ** 2 + (y - sy) ** 2)
        g = np.exp(-(d / glow) ** 2)[..., None]
        col = col + g * srgb_to_lin(hexc(scol)) * 0.55
        disc = smoothstep(sr * 1.04, sr * 0.96, d)[..., None]
        col = col * (1 - disc) + disc * srgb_to_lin(hexc(scol))
    if stars:
        n = stars
        sxs = rng.uniform(0, ww, n)
        sys = rng.uniform(0, hh * 0.5, n) ** 1.0
        sizes = rng.uniform(0.8, 2.2, n)
        bright = rng.uniform(0.25, 1.0, n)
        for px, py, s, b in zip(sxs, sys, sizes, bright):
            x0, x1 = int(max(px - 6, 0)), int(min(px + 7, ww))
            y0, y1 = int(max(py - 6, 0)), int(min(py + 7, hh))
            yy, xx = np.mgrid[y0:y1, x0:x1]
            g = b * np.exp(-(((xx - px) ** 2 + (yy - py) ** 2) / (s * s)))
            fade = 1 - smoothstep(0.25, 0.5, py / hh)
            col[y0:y1, x0:x1] += (g * fade)[..., None] * np.array([0.9, 0.92, 1.0]) * 0.6
    fg = np.zeros((hh, ww))
    xs = np.linspace(0, 1, ww)
    for L in layers:
        # undulating base line so the valleys are not flat terraces
        prof = L["base"] + L.get("swell", 0.022) * fractal_1d(ww, rng, octaves=3, base_period=0.6, gain=0.5)
        for pk in L.get("peaks", ()):
            px, py, wl, wr = pk if len(pk) == 4 else (pk[0], pk[1], pk[2], pk[2])
            d = np.where(xs < px, (px - xs) / wl, (xs - px) / wr)
            f = np.clip(d, 0, 1)
            # near-straight flanks that ease into the base line
            prof = np.minimum(prof, py + (prof - py) * (1 - (1 - f) ** 1.6) ** 0.9)
        # multi-scale roughness: big shoulders, then crags
        prof = prof + L.get("rough", 0.012) * fractal_1d(ww, rng, octaves=9, base_period=L.get("period", 0.25), gain=0.58)
        # round the summits a little (sigma ~1 output px)
        from scipy.ndimage import gaussian_filter1d
        prof = gaussian_filter1d(prof, SS * 0.8, mode="nearest")
        top = prof[None, :]
        inside = smoothstep(top - 0.6 / hh, top + 0.6 / hh, y)          # AA edge at 4x
        depth = np.clip((y - top) / L.get("fade", 0.25), 0, 1)[..., None]
        c_top, c_bot = srgb_to_lin(hexc(L["top"])), srgb_to_lin(hexc(L["bottom"]))
        lc = c_top * (1 - depth) + c_bot * depth
        if mist and L.get("haze"):
            # valley fog lying at the foot of the layer, broken up along x
            fy = L["base"] + 0.012 * fractal_1d(ww, rng, octaves=4, base_period=0.3)[None, :]
            haze = (smoothstep(fy - 0.10, fy + 0.01, y) * (1 - smoothstep(fy + 0.01, fy + 0.10, y)))[..., None]
            lc = lc * (1 - haze * mist) + haze * mist * srgb_to_lin(hexc(L["haze"]))
        col = col * (1 - inside[..., None]) + lc * inside[..., None]
        fg = np.maximum(fg, inside)
    out = lin_to_srgb(col)
    return downsample(out), np.clip(downsample(fg), 0, 1)


# ----------------------------------------------------------------------------
# wallpaper list (order = persisted index; never reorder the first four)
# ----------------------------------------------------------------------------

def specs():
    return [
        dict(id="01_alpine_dawn", kind="photo", file=SHEET,
             # zoomed 1.18x into the upper-left so the peaks rise into the clock
             box=(CELL["TL"][0], CELL["TL"][1] + 127, CELL["TL"][0] + 390, CELL["TL"][3]),
             sky=sky_alpine, ridge=dict(y_from=60, run=6, smooth=5), clock_range=(60, 84)),
        dict(id="02_underwater_teal", kind="photo", file=SHEET, box=CELL["TR"],
             fg=fg_light_rays, clock_range=(56, 90)),
        dict(id="03_misty_forest", kind="photo", file=SHEET, box=CELL["BL"],
             sky=sky_forest, ridge=dict(y_from=110, run=6, smooth=5), clock_range=(52, 76)),
        dict(id="04_iridescent_glass", kind="photo", file=SHEET, box=CELL["BR"],
             fg=fg_glass_on_dark, clock_range=(56, 96)),
        dict(id="05_night_summit", kind="photo", file="8542329.jpg",
             box=(1920 - 389, 740, 1920 + 389, 2140), sharpen=(0.8, 35, 2),
             sky=sky_summit, ridge=dict(y_from=40, run=4, smooth=5), clock_range=(56, 84)),
        dict(id="06_pastel_glass", kind="photo", file="yue-ma-mQEjK67BCTA-unsplash.jpg",
             box=(830, 0, 2163, 2400), sharpen=(0.6, 25, 2),
             fg=fg_ribbon_on_gradient, clock_range=(56, 96)),
        dict(id="07_aurora_bloom", kind="blobs", args=dict(
            base_top="#05061A", base_bottom="#0D0420", seed=3, warp=0.05, vignette=0.15, fg_blob=1,
            blobs=[(0.05, 0.16, 0.50, 0.34, "#3A2BFF", 0.95), (1.02, 0.30, 0.46, 0.30, "#FF2E8A", 0.90),
                   (0.40, 0.55, 0.50, 0.26, "#7A2CFF", 0.85), (0.02, 0.82, 0.48, 0.30, "#00A6FF", 0.90),
                   (0.95, 0.95, 0.42, 0.26, "#FF6A3D", 0.80)]), clock_range=(56, 96)),
        dict(id="08_peach_glow", kind="blobs", args=dict(
            base_top="#FFB98F", base_bottom="#FFA9BF", seed=11, warp=0.05, fg_blob=1,
            blobs=[(0.00, 0.10, 0.52, 0.32, "#FF7A3D", 0.95), (1.02, 0.28, 0.46, 0.28, "#FF3F73", 0.90),
                   (0.50, 0.17, 0.46, 0.20, "#FF6A55", 0.70), (0.40, 0.55, 0.52, 0.25, "#FFA928", 0.85),
                   (0.98, 0.78, 0.48, 0.28, "#A066FF", 0.90), (0.05, 0.96, 0.50, 0.26, "#FF5C86", 0.90)]),
             clock_range=(56, 96)),
        dict(id="09_blue_hour", kind="ridges", args=dict(
            seed=21, stars=170, mist=0.45,
            sky_stops=[(0.0, "#080D2A"), (0.16, "#162055"), (0.34, "#3E3D7C"), (0.48, "#A97A9F"), (0.60, "#E8B3A6"), (1.0, "#F2C3AE")],
            layers=[
                dict(base=0.44, peaks=[(0.62, 0.200, 0.55, 0.50), (0.02, 0.32, 0.30, 0.25)],
                     rough=0.030, period=0.22, top="#6B6AA0", bottom="#55578C", fade=0.22, haze="#B996B5"),
                dict(base=0.56, peaks=[(0.22, 0.40, 0.45, 0.45), (0.95, 0.44, 0.3, 0.3)], rough=0.026, period=0.25,
                     top="#3F4278", bottom="#2F3265", fade=0.25, haze="#8C7CA6"),
                dict(base=0.69, peaks=[(0.80, 0.53, 0.50, 0.40)], rough=0.022, period=0.3,
                     top="#24284F", bottom="#1A1D40", fade=0.25, haze="#5F5A86"),
                dict(base=0.84, peaks=[(0.20, 0.69, 0.55, 0.55)], rough=0.018, period=0.35,
                     top="#121430", bottom="#0C0D24", fade=0.25, haze="#38365E"),
                dict(base=0.98, peaks=[(0.75, 0.86, 0.70, 0.6)], rough=0.012, period=0.4,
                     top="#07081A", bottom="#04040E", fade=0.2),
            ]), clock_range=(60, 84)),
        dict(id="10_desert_dusk", kind="ridges", args=dict(
            seed=5, mist=0.40, sun=(0.30, 0.37, 0.050, "#FFE6B0", 0.20),
            sky_stops=[(0.0, "#2E1850"), (0.16, "#713A78"), (0.32, "#D0616F"), (0.44, "#F79A68"), (0.56, "#FFC88E"), (1.0, "#FFD9A6")],
            layers=[
                dict(base=0.47, peaks=[(0.68, 0.205, 0.62, 0.55), (0.0, 0.36, 0.25, 0.25)], rough=0.030, period=0.22,
                     top="#B9606F", bottom="#9C4C63", fade=0.22, haze="#F4A27C"),
                dict(base=0.59, peaks=[(0.28, 0.43, 0.45, 0.45), (1.0, 0.47, 0.3, 0.3)], rough=0.026, period=0.25,
                     top="#82395A", bottom="#682D4D", fade=0.25, haze="#D98276"),
                dict(base=0.73, peaks=[(0.84, 0.57, 0.55, 0.40)], rough=0.022, period=0.3,
                     top="#512343", bottom="#3D1936", fade=0.25, haze="#A65A6C"),
                dict(base=0.89, peaks=[(0.18, 0.73, 0.55, 0.55)], rough=0.016, period=0.35,
                     top="#2B1026", bottom="#1B0A19", fade=0.22),
            ]), clock_range=(60, 84)),
    ]


# ----------------------------------------------------------------------------
# depth band
# ----------------------------------------------------------------------------

def choose_clock_y(font, mask, lo, hi, target=0.18, worst_cap=0.35):
    best = None
    for cy in range(lo, hi + 1):
        mean, worst = occlusion(font, mask, cy)
        if worst > worst_cap:
            continue
        score = abs(mean - target) + 0.004 * abs(cy - CLOCK_Y_DEFAULT)
        if best is None or score < best[0]:
            best = (score, cy, mean, worst)
    return best


def depth_band(mask: np.ndarray, clock_y: int):
    a = np.clip(np.round(mask * 255), 0, 255).astype(np.uint8)
    a[a < 6] = 0
    y0, y1 = clock_y, min(clock_y + CLOCK_LINE_H + 1, H)
    region = a[y0:y1, CLOCK_X0:CLOCK_X1]
    rows = np.where(region.max(1) > 0)[0]
    cols = np.where(region.max(0) > 0)[0]
    if not len(rows):
        return None
    by0, by1 = y0 + rows[0], y0 + rows[-1] + 1
    bx0, bx1 = CLOCK_X0 + cols[0], CLOCK_X0 + cols[-1] + 1
    bx0 -= bx0 & 1                      # even x / width keeps rows word aligned
    bx1 += bx1 & 1
    bx1 = min(bx1, W)
    return bx0, by0, bx1 - bx0, by1 - by0, a[by0:by1, bx0:bx1]


def write_depth(path: Path, clock_y: int, band) -> int:
    x, y, w, h, alpha = band
    blob = struct.pack("<4sHHHHHH", b"DDP1", clock_y, x, y, w, h, 0) + alpha.tobytes()
    path.write_bytes(blob)
    return len(blob)


# ----------------------------------------------------------------------------

def preview(rgb8: np.ndarray, mask, font, clock_y, path: Path):
    """Lock-screen mock: wallpaper, clock, then the foreground on top."""
    img = rgb8.astype(np.float64) / 255.0
    ca = clock_alpha(font, "9:41", clock_y)[..., None]
    comp = img * (1 - ca) + ca
    if mask is not None:
        m = mask[..., None]
        band = np.zeros_like(m)
        y0, y1 = clock_y, clock_y + CLOCK_LINE_H + 1
        band[y0:y1, CLOCK_X0:CLOCK_X1] = 1
        comp = comp * (1 - m * band) + img * m * band
    from_f(comp).save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=str(Path.home() / "Downloads"), help="folder with the source photos")
    ap.add_argument("--preview", default=None, help="write lock-screen mock PNGs here")
    ap.add_argument("--only", default=None, help="comma separated ids")
    ap.add_argument("--out", default=str(OUT), help="asset output folder")
    args = ap.parse_args()
    out_dir = Path(args.out)
    src = Path(args.src)
    font = load_clock_font()
    out_dir.mkdir(parents=True, exist_ok=True)
    pv = Path(args.preview) if args.preview else None
    if pv:
        pv.mkdir(parents=True, exist_ok=True)
    for spec in specs():
        if args.only and spec["id"] not in args.only.split(","):
            continue
        if spec["kind"] == "photo":
            rgb, mask = photo_wall(src, spec)
        elif spec["kind"] == "blobs":
            rgb, mask = blobs_wall(**spec["args"])
        else:
            rgb, mask = ridges_wall(**spec["args"])
        rgb8 = dither565(rgb)
        name = spec["id"]
        write_bmp(out_dir / f"{name}.bmp", rgb8)
        sh = H // STRIPS
        for i in range(STRIPS):
            write_bmp(out_dir / f"{name}_{i + 1:02d}.bmp", rgb8[i * sh:(i + 1) * sh])
        th = from_f(rgb).resize((THUMB_W, THUMB_H), Image.LANCZOS, box=crop_box_to_aspect((0, 0, W, H), THUMB_W / THUMB_H))
        write_bmp(out_dir / f"thumb_{name}.bmp", dither565(to_f(unsharp(th, 0.5, 30, 1))))
        depth_path = out_dir / f"{name}_depth.bin"
        info = "no depth"
        clock_y = CLOCK_Y_DEFAULT
        if pv and mask is not None:
            from_f(np.repeat(mask[..., None], 3, -1) * 0.6 + rgb * 0.4).save(pv / f"{name}_rawmask.png")
        if mask is not None and spec.get("clock_range"):
            pick = choose_clock_y(font, mask, *spec["clock_range"])
            band = depth_band(mask, pick[1]) if pick else None
            if pick and band and pick[2] >= 0.04:
                clock_y = pick[1]
                size = write_depth(depth_path, clock_y, band)
                info = (f"depth clock_y={clock_y} hidden mean={pick[2]:.0%} worst={pick[3]:.0%} "
                        f"band x={band[0]} y={band[1]} {band[2]}x{band[3]} ({size} B)")
            else:
                mask = None
                info = "depth disabled (subject not reachable within the clock range)"
        if mask is None and depth_path.exists():
            depth_path.unlink()
        print(f"{name}: {info}")
        if pv:
            preview(rgb8, mask, font, clock_y, pv / f"{name}_lock.png")
            if mask is not None:
                from_f(np.repeat(mask[..., None], 3, -1)).save(pv / f"{name}_mask.png")


if __name__ == "__main__":
    main()
