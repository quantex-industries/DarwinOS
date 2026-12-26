#!/usr/bin/env python3
"""
make-custom-icons.py - draw the app glyphs that the stock icon set does not
cover, so every app on the Darwin Home screen has its own picture.

Each glyph is drawn white-on-black at 4x (192 px), downsampled to the 48 px A8
masks home.c bakes onto a coloured squircle (home_icons_mask.h format). The
output header also carries s_custom_icons[]: SBID -> mask + plate gradient +
glyph colour, which home.c consults before its name matching.

    py -3 launcher/scripts/make-custom-icons.py   (writes source/apps/home/home_icons_custom.h)
"""
import math
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

S = 192            # drawing canvas (4x)
OUT = 48
FONTS = Path(r"C:\Windows\Fonts")
HERE = Path(__file__).resolve().parent
DEST = HERE.parent / "source" / "apps" / "home" / "home_icons_custom.h"


def font(name, size, index=0):
    return ImageFont.truetype(str(FONTS / name), size, index=index)


def canvas():
    im = Image.new("L", (S, S), 0)
    return im, ImageDraw.Draw(im)


def text_center(d, txt, f, cx=S / 2, cy=S / 2, fill=255):
    b = d.textbbox((0, 0), txt, font=f)
    d.text((cx - (b[0] + b[2]) / 2, cy - (b[1] + b[3]) / 2), txt, font=f, fill=fill)


def rrect(d, box, r, fill=None, outline=None, width=1):
    d.rounded_rectangle(box, radius=r, fill=fill, outline=outline, width=width)


# ---- glyphs (content kept inside ~26..166 so the squircle keeps a margin) ----

def g_breakout():
    im, d = canvas()
    for row in range(3):
        for col in range(4):
            x = 34 + col * 32
            y = 40 + row * 20
            rrect(d, (x, y, x + 26, y + 13), 4, fill=255)
    d.ellipse((88, 104, 106, 122), fill=255)
    rrect(d, (58, 146, 134, 158), 6, fill=255)
    return im


def g_chess():
    im, d = canvas()
    text_center(d, "\u265E", font("seguisym.ttf", 140), cy=92)
    return im


def g_crosswords():
    im, d = canvas()
    n, x0, y0, c = 5, 36, 36, 24
    black = {(0, 3), (1, 1), (2, 4), (3, 0), (4, 2), (1, 3)}
    for r in range(n):
        for k in range(n):
            box = (x0 + k * c, y0 + r * c, x0 + k * c + c, y0 + r * c + c)
            if (r, k) in black:
                d.rectangle(box, fill=255)
            else:
                d.rectangle(box, outline=255, width=4)
    return im


def card(d, box, r=12, width=7):
    rrect(d, box, r, outline=255, width=width)


def g_freecell():
    im, d = canvas()
    for i in range(4):                       # the four free cells
        x = 30 + i * 34
        rrect(d, (x, 30, x + 28, 62), 5, outline=255, width=5)
    card(d, (60, 76, 132, 166))
    text_center(d, "\u2663", font("seguisym.ttf", 56), cy=120)
    return im


def g_2048():
    im, d = canvas()
    rrect(d, (28, 52, 164, 140), 18, fill=255)
    text_center(d, "2048", font("arialbd.ttf", 46), cy=96, fill=0)
    return im


def g_golf():
    im, d = canvas()
    d.line((80, 40, 80, 150), fill=255, width=9)
    d.polygon([(84, 40), (148, 62), (84, 84)], fill=255)
    d.ellipse((40, 144, 152, 166), outline=255, width=7)
    d.ellipse((116, 124, 136, 144), fill=255)
    return im


def g_headsup():
    im, d = canvas()
    rrect(d, (46, 30, 146, 162), 16, fill=255)
    text_center(d, "?!", font("arialbd.ttf", 74), cy=98, fill=0)
    return im


def g_holdem():
    im, d = canvas()
    a = Image.new("L", (S, S), 0)
    da = ImageDraw.Draw(a)
    rrect(da, (64, 40, 136, 140), 12, fill=255)
    text_center(da, "\u2660", font("seguisym.ttf", 58), cx=100, cy=90, fill=0)
    a = a.rotate(-14, resample=Image.BICUBIC, center=(100, 100))
    b = Image.new("L", (S, S), 0)
    db = ImageDraw.Draw(b)
    rrect(db, (52, 52, 124, 152), 12, fill=255)
    text_center(db, "\u2665", font("seguisym.ttf", 58), cx=88, cy=102, fill=0)
    b = b.rotate(12, resample=Image.BICUBIC, center=(88, 102))
    im.paste(a, (6, -8), a)
    # card b drawn over a with a dark gap around it
    gap = b.point(lambda v: 255 if v > 0 else 0)
    im.paste(0, (0, 0), gap.resize((S, S)))
    im.paste(b, (0, 0), b)
    return im


def g_mahjong():
    im, d = canvas()
    rrect(d, (48, 28, 144, 164), 14, outline=255, width=8)
    text_center(d, "\u4e2d", font("msyhbd.ttc", 76), cy=96)
    return im


def g_match3():
    im, d = canvas()
    d.polygon([(48, 52), (72, 80), (48, 108), (24, 80)], fill=255)          # diamond
    d.ellipse((76, 56, 116, 96), fill=255)                                  # orb
    d.polygon([(144, 54), (168, 98), (120, 98)], fill=255)                  # triangle
    d.rectangle((30, 114, 66, 150), fill=255)                               # square
    d.polygon([(96, 108), (118, 124), (110, 150), (82, 150), (74, 124)], fill=255)  # pentagon
    d.ellipse((124, 112, 162, 150), outline=255, width=9)                   # ring
    return im


def g_mine():
    im, d = canvas()
    cx, cy = 96, 100
    for k in range(8):
        a = k * math.pi / 4
        d.line((cx + math.cos(a) * 28, cy + math.sin(a) * 28, cx + math.cos(a) * 62, cy + math.sin(a) * 62),
               fill=255, width=12)
    d.ellipse((cx - 44, cy - 44, cx + 44, cy + 44), fill=255)
    d.ellipse((cx - 26, cy - 26, cx - 8, cy - 8), fill=0)                  # highlight
    return im


def g_pong():
    im, d = canvas()
    rrect(d, (30, 52, 44, 112), 5, fill=255)
    rrect(d, (148, 84, 162, 144), 5, fill=255)
    for y in range(34, 162, 22):
        d.rectangle((93, y, 99, y + 12), fill=255)
    d.ellipse((60, 120, 80, 140), fill=255)
    return im


def g_quiz():
    im, d = canvas()
    d.ellipse((30, 30, 162, 162), outline=255, width=11)
    text_center(d, "?", font("arialbd.ttf", 100), cy=98)
    return im


def g_rhythm():
    im, d = canvas()
    text_center(d, "\u266B", font("seguisym.ttf", 108), cx=86, cy=80)
    for i, h in enumerate((30, 52, 22, 42)):
        x = 112 + i * 14
        d.rectangle((x, 160 - h, x + 9, 160), fill=255)
    return im


def g_simon():
    im, d = canvas()
    box = (28, 28, 164, 164)
    for k in range(4):
        d.pieslice(box, k * 90 + 4, k * 90 + 86, fill=255)
    d.ellipse((70, 70, 122, 122), fill=0)
    return im


def g_snake():
    im, d = canvas()
    pts = [(40, 140), (40, 96), (96, 96), (96, 52), (148, 52), (148, 100)]
    d.line(pts, fill=255, width=22, joint="curve")
    for p in (pts[0], pts[-1]):
        d.ellipse((p[0] - 11, p[1] - 11, p[0] + 11, p[1] + 11), fill=255)
    d.ellipse((141, 92, 147, 98), fill=0)                                    # eye
    d.ellipse((120, 128, 150, 158), fill=255)                               # apple
    d.line((135, 128, 140, 116), fill=255, width=5)
    return im


def g_solitaire():
    im, d = canvas()
    for i, ang in enumerate((-20, 0, 20)):
        c = Image.new("L", (S, S), 0)
        dc = ImageDraw.Draw(c)
        rrect(dc, (66, 36, 126, 124), 10, fill=255)
        rrect(dc, (72, 42, 120, 118), 7, fill=0)
        if i == 2:
            rrect(dc, (66, 36, 126, 124), 10, fill=255)
            text_center(dc, "A\u2660", font("arialbd.ttf", 30), cx=96, cy=80, fill=0)
        c = c.rotate(-ang, resample=Image.BICUBIC, center=(96, 150))
        im.paste(0, (0, 0), c.point(lambda v: 255 if v > 0 else 0))
        im.paste(c, (0, 0), c)
    return im


def g_sudoku():
    im, d = canvas()
    x0, c = 34, 41
    d.rectangle((x0, x0, x0 + 3 * c, x0 + 3 * c), outline=255, width=8)
    for k in (1, 2):
        d.line((x0 + k * c, x0, x0 + k * c, x0 + 3 * c), fill=255, width=4)
        d.line((x0, x0 + k * c, x0 + 3 * c, x0 + k * c), fill=255, width=4)
    f = font("arialbd.ttf", 30)
    for (r, k, t) in ((0, 0, "5"), (1, 1, "3"), (2, 2, "9"), (0, 2, "1"), (2, 0, "7")):
        text_center(d, t, f, cx=x0 + k * c + c / 2, cy=x0 + r * c + c / 2 + 1)
    return im


def g_tetris():
    im, d = canvas()
    c = 30
    cells = [(1, 0), (0, 1), (1, 1), (2, 1),          # T
             (4, 1), (4, 2), (4, 3), (3, 3),          # J
             (0, 3), (1, 3), (1, 4), (2, 4)]          # Z
    for (x, y) in cells:
        px, py = 22 + x * c, 22 + y * c
        rrect(d, (px + 2, py + 2, px + c - 2, py + c - 2), 4, fill=255)
    return im


def g_tictactoe():
    im, d = canvas()
    a, b = 76, 116
    for v in (a, b):
        d.line((v, 34, v, 158), fill=255, width=8)
        d.line((34, v, 158, v), fill=255, width=8)
    d.line((42, 42, 66, 66), fill=255, width=9); d.line((66, 42, 42, 66), fill=255, width=9)
    d.ellipse((84, 84, 108, 108), outline=255, width=8)
    d.line((126, 126, 150, 150), fill=255, width=9); d.line((150, 126, 126, 150), fill=255, width=9)
    d.ellipse((124, 42, 150, 68), outline=255, width=8)
    return im


def g_tiltball():
    im, d = canvas()
    d.polygon([(26, 140), (166, 108), (166, 124), (26, 156)], fill=255)    # tilted plane
    d.ellipse((78, 60, 128, 110), fill=255)                                 # ball
    d.ellipse((90, 70, 104, 84), fill=0)
    d.ellipse((126, 128, 152, 140), fill=0)                                 # hole
    return im


def g_tower():
    im, d = canvas()
    for i, w in enumerate((128, 104, 80, 56)):
        y = 148 - i * 30
        rrect(d, (96 - w / 2, y, 96 + w / 2, y + 24), 5, fill=255)
    return im


def g_wordle():
    im, d = canvas()
    f = font("arialbd.ttf", 34)
    for i, ch in enumerate("WORD"):
        r, k = divmod(i, 2)
        x, y = 40 + k * 58, 40 + r * 58
        rrect(d, (x, y, x + 52, y + 52), 6, fill=255)
        text_center(d, ch, f, cx=x + 26, cy=y + 27, fill=0)
    return im


def g_dictionary():
    im, d = canvas()
    text_center(d, "Aa", font("segoeuib.ttf", 92), cy=88)
    d.line((48, 146, 144, 146), fill=255, width=8)
    return im


def g_countdown():
    im, d = canvas()
    d.rectangle((50, 30, 142, 42), fill=255)
    d.rectangle((50, 150, 142, 162), fill=255)
    d.polygon([(60, 42), (132, 42), (100, 96), (92, 96)], outline=255, width=8)
    d.polygon([(92, 96), (100, 96), (132, 150), (60, 150)], outline=255, width=8)
    d.polygon([(74, 150), (118, 150), (96, 118)], fill=255)                 # sand
    return im


def g_elements():
    im, d = canvas()
    rrect(d, (36, 36, 156, 156), 12, outline=255, width=9)
    text_center(d, "H", font("arialbd.ttf", 76), cy=104)
    text_center(d, "1", font("arialbd.ttf", 26), cx=58, cy=58)
    return im


def g_entrain():
    im, d = canvas()
    for i, (amp, ph) in enumerate(((20, 0.0), (14, 1.2), (9, 2.4))):
        y0 = 64 + i * 32
        pts = [(x, y0 + amp * math.sin(x / 14.0 + ph)) for x in range(28, 166, 3)]
        d.line(pts, fill=255, width=8, joint="curve")
    return im


ICONS = [
    # sbid,            name,          fn,            top,      bottom,   glyph
    ("hb.breakout",    "breakout",    g_breakout,    0x5AC8FA, 0x0A6CFF, 0xFFFFFF),
    ("hb.chess",       "chess",       g_chess,       0xA0784F, 0x5C4033, 0xFFFFFF),
    ("hb.crosswords",  "crosswords",  g_crosswords,  0xFFFFFF, 0xE6E6EB, 0x1C1C1E),
    ("hb.freecell",    "freecell",    g_freecell,    0x3DCB6A, 0x1E7A34, 0xFFFFFF),
    ("hb.g2048",       "g2048",       g_2048,        0xF6C25B, 0xEC9A2E, 0xFFFFFF),
    ("hb.golf",        "golf",        g_golf,        0x8BDB6B, 0x2F9E48, 0xFFFFFF),
    ("hb.headsup",     "headsup",     g_headsup,     0xFF6B9A, 0xD6336C, 0xFFFFFF),
    ("hb.holdem",      "holdem",      g_holdem,      0x2E8B57, 0x14532D, 0xFFFFFF),
    ("hb.mahjong",     "mahjong",     g_mahjong,     0xFFFFFF, 0xEDE6D3, 0xC62828),
    ("hb.match3",      "match3",      g_match3,      0xC77DFF, 0x7B2CBF, 0xFFFFFF),
    ("hb.minesweeper", "minesweeper", g_mine,        0xD1D1D6, 0x8E8E93, 0x1C1C1E),
    ("hb.pong",        "pong",        g_pong,        0x3A3A3C, 0x0A0A0A, 0xFFFFFF),
    ("hb.quiz",        "quiz",        g_quiz,        0xFFD60A, 0xFF9500, 0xFFFFFF),
    ("hb.rhythm",      "rhythm",      g_rhythm,      0xFF4FA3, 0x9B30F0, 0xFFFFFF),
    ("hb.simonsays",   "simonsays",   g_simon,       0x6E6CF0, 0x3634A3, 0xFFFFFF),
    ("hb.snake",       "snake",       g_snake,       0xA8E063, 0x4C9A2A, 0xFFFFFF),
    ("hb.solitaire",   "solitaire",   g_solitaire,   0x2F8BFF, 0x0040DD, 0xFFFFFF),
    ("hb.sudoku",      "sudoku",      g_sudoku,      0xFFFFFF, 0xE9E9EE, 0x0A84FF),
    ("hb.tetris",      "tetris",      g_tetris,      0x7B79FF, 0x3A37C9, 0xFFFFFF),
    ("hb.tictactoe",   "tictactoe",   g_tictactoe,   0xFFA640, 0xFF6B00, 0xFFFFFF),
    ("hb.tiltball",    "tiltball",    g_tiltball,    0x64D2FF, 0x0A84FF, 0xFFFFFF),
    ("hb.tower",       "tower",       g_tower,       0xFF6B5E, 0xC1271C, 0xFFFFFF),
    ("hb.wordle",      "wordle",      g_wordle,      0x79B86F, 0x4A8A44, 0xFFFFFF),
    ("hb.dictionary",  "dictionary",  g_dictionary,  0x98989D, 0x48484A, 0xFFFFFF),
    ("hb.countdown",   "countdown",   g_countdown,   0xFFB340, 0xE8590C, 0xFFFFFF),
    ("hb.elements",    "elements",    g_elements,    0x3CC8DC, 0x00808F, 0xFFFFFF),
    ("hb.entrain",     "entrain",     g_entrain,     0x6E6CF0, 0x1E1B6E, 0xFFFFFF),
]

# Apps that get a stock glyph of their own (one the name match would not pick)
STOCK = [
    ("hb.blocks",  "home_icon_minecraft_mask",    0x80C659, 0x3B7A28, 0xFFFFFF),
    ("hb.ios",     "home_icon_ios18_mask",        0x3A3A3C, 0x0A0A0A, 0xFFFFFF),
    ("hb.itunes",  "home_icon_music_treble_mask", 0xFC5C9C, 0xA23CFD, 0xFFFFFF),
    ("hb.opengl",  "home_icon_reality_cube_mask", 0x8280FF, 0x3D3BC4, 0xFFFFFF),
]


def to_mask(im):
    small = im.resize((OUT, OUT), Image.LANCZOS)
    return bytes(small.getdata())


def main():
    out = ["/* Generated by launcher/scripts/make-custom-icons.py - do not edit. */",
           "#ifndef HOME_ICONS_CUSTOM_H", "#define HOME_ICONS_CUSTOM_H", '#include "lvgl.h"', ""]
    for sbid, name, fn, *_ in ICONS:
        data = to_mask(fn())
        out.append(f"static const uint8_t home_icon_c_{name}_pixels[{OUT * OUT}] = {{")
        for i in range(0, len(data), 24):
            out.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i + 24]) + ",")
        out.append("};")
        out.append(f"static const lv_image_dsc_t home_icon_c_{name}_mask = {{")
        out.append(f"    .header = {{ .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .flags = 0, "
                   f".w = {OUT}, .h = {OUT}, .stride = {OUT} }},")
        out.append(f"    .data_size = sizeof(home_icon_c_{name}_pixels),")
        out.append(f"    .data = home_icon_c_{name}_pixels")
        out.append("};")
        out.append("")
    out.append("/* SBID -> glyph and colours: one picture per app, no repeats. */")
    out.append("static const struct {")
    out.append("    const char *sbid;")
    out.append("    const lv_image_dsc_t *mask;")
    out.append("    uint32_t top, bottom, glyph;")
    out.append("} s_custom_icons[] = {")
    for sbid, name, _, t, b, g in ICONS:
        out.append(f'    {{ "{sbid}", &home_icon_c_{name}_mask, 0x{t:06X}, 0x{b:06X}, 0x{g:06X} }},')
    for sbid, mask, t, b, g in STOCK:
        out.append(f'    {{ "{sbid}", &{mask}, 0x{t:06X}, 0x{b:06X}, 0x{g:06X} }},')
    out.append("};")
    out.append("")
    out.append("#endif")
    DEST.write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    # contact sheet for review
    sheet = Image.new("L", (OUT * 8 + 9, OUT * 4 + 5), 40)
    for i, (_, _, fn, *_r) in enumerate(ICONS):
        sheet.paste(fn().resize((OUT, OUT), Image.LANCZOS), (1 + (i % 8) * (OUT + 1), 1 + (i // 8) * (OUT + 1)))
    sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST).save(HERE / "custom-icons-sheet.png")
    print(f"wrote {DEST} ({len(ICONS)} custom glyphs, {len(STOCK)} stock mappings)")


if __name__ == "__main__":
    main()
