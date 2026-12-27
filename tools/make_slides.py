#!/usr/bin/env python3
"""Generate Apple-style marketing slides for the DarwinOS GitHub README.

Renders iPod nano 7G device frames (varied colors / angles / counts) with
pixel-faithful recreations of the NEW screens we shipped, composited onto clean
Apple-product-page slide canvases. Pure Pillow -> PNG (no SVG rasterizer needed).

Output: docs/media/slides/*.png   Run with the Windows Python + Pillow.
"""
import os, json, math
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "media" / "slides"
OUT.mkdir(parents=True, exist_ok=True)

SS = 2  # global supersample for the final slide

FA_OTF = str(ROOT / "tools" / "dependencies" / "fontawesome" / "otfs" / "Font Awesome 7 Free-Solid-900.otf")
FA_META = json.load(open(ROOT / "tools" / "dependencies" / "fontawesome" / "metadata" / "icons.json"))

WINF = Path("C:/Windows/Fonts")
def _f(name):
    p = WINF / name
    return str(p) if p.exists() else None
F_REG = _f("segoeui.ttf") or _f("arial.ttf")
F_SB  = _f("seguisb.ttf") or _f("segoeuib.ttf") or F_REG
F_BOLD= _f("segoeuib.ttf") or F_REG
F_LIGHT=_f("segoeuil.ttf") or F_REG

_fc = {}
def font(path, size):
    key = (path, int(size))
    if key not in _fc:
        _fc[key] = ImageFont.truetype(path, int(size))
    return _fc[key]

def fa_char(name):
    n = name if name in FA_META else "shapes"
    return chr(int(FA_META[n]["unicode"], 16))

# ---------------------------------------------------------------- primitives

def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i]-a[i])*t)) for i in range(3))

def vgrad(w, h, top, bottom):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        c = lerp(top, bottom, y/max(1, h-1))
        for x in range(w):
            px[x, y] = c
    return img

def vgrad_fast(w, h, top, bottom):
    col = Image.new("RGB", (1, h))
    pc = col.load()
    for y in range(h):
        pc[0, y] = lerp(top, bottom, y/max(1, h-1))
    return col.resize((w, h))

def rounded_mask(w, h, r):
    m = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(m)
    d.rounded_rectangle([0, 0, w-1, h-1], radius=r, fill=255)
    return m

def squircle(size, top, bottom, radius_frac=0.235):
    """iOS-ish rounded-square tile with a 2-stop vertical gradient + top gloss."""
    s = size
    g = vgrad_fast(s, s, top, bottom).convert("RGBA")
    # subtle top gloss
    gloss = Image.new("L", (s, s), 0)
    gd = ImageDraw.Draw(gloss)
    gd.ellipse([-s*0.2, -s*0.85, s*1.2, s*0.45], fill=46)
    g = Image.composite(Image.new("RGBA", (s, s), (255, 255, 255, 255)), g, gloss)
    g.putalpha(rounded_mask(s, s, int(s*radius_frac)))
    return g

def glyph_img(name, px, color=(255, 255, 255)):
    f = font(FA_OTF, px)
    ch = fa_char(name)
    tmp = Image.new("RGBA", (px*2, px*2), (0, 0, 0, 0))
    d = ImageDraw.Draw(tmp)
    bb = d.textbbox((0, 0), ch, font=f)
    w, h = bb[2]-bb[0], bb[3]-bb[1]
    d.text((-bb[0], -bb[1]), ch, font=f, fill=color + (255,))
    return tmp.crop((0, 0, max(1, w), max(1, h)))

def paste_center(dst, src, cx, cy):
    dst.alpha_composite(src, (int(cx - src.width/2), int(cy - src.height/2)))

def app_icon(size, top, bottom, glyph=None, glyph_color=(255, 255, 255),
             glyph_frac=0.52, custom=None):
    ic = squircle(size, top, bottom)
    if custom == "duskbanner":
        draw_crossed_swords(ic, size)
    elif glyph:
        g = glyph_img(glyph, int(size*glyph_frac), glyph_color)
        paste_center(ic, g, size/2, size/2)
    return ic

def draw_crossed_swords(ic, s):
    """Clash-style crossed swords over a shield, ivory on the gradient tile."""
    d = ImageDraw.Draw(ic)
    ivory = (255, 244, 214, 255)
    # shield silhouette
    cx = s/2
    sh = [(cx, s*0.20), (s*0.74, s*0.30), (s*0.74, s*0.56),
          (cx, s*0.82), (s*0.26, s*0.56), (s*0.26, s*0.30)]
    d.polygon(sh, outline=ivory, width=max(2, int(s*0.03)))
    # two swords
    for sign in (-1, 1):
        lay = Image.new("RGBA", (s, s), (0, 0, 0, 0))
        ld = ImageDraw.Draw(lay)
        bw = s*0.055
        ld.rectangle([cx-bw/2, s*0.16, cx+bw/2, s*0.80], fill=ivory)      # blade
        ld.polygon([(cx-bw/2, s*0.16), (cx+bw/2, s*0.16), (cx, s*0.10)], fill=ivory)  # tip
        ld.rectangle([cx-s*0.12, s*0.66, cx+s*0.12, s*0.66+bw*0.9], fill=ivory)  # guard
        ld.rectangle([cx-bw*0.7, s*0.80, cx+bw*0.7, s*0.88], fill=ivory)  # grip
        lay = lay.rotate(sign*38, center=(cx, s*0.52), resample=Image.BICUBIC)
        ic.alpha_composite(lay)

# ---------------------------------------------------------------- screen chrome

W, H = 240, 432  # logical screen
def screen(bg_top, bg_bottom):
    img = vgrad_fast(W, H, bg_top, bg_bottom).convert("RGBA")
    return img

def status_bar(img, dark=True, label="9:41"):
    d = ImageDraw.Draw(img)
    col = (255, 255, 255, 255) if dark else (0, 0, 0, 255)
    f = font(F_SB, 15)
    d.text((12, 6), label, font=f, fill=col)
    # battery + signal on the right
    bx, by = W-30, 9
    d.rounded_rectangle([bx, by, bx+20, by+10], radius=2, outline=col, width=1)
    d.rectangle([bx+20, by+3, bx+22, by+7], fill=col)
    d.rounded_rectangle([bx+1.5, by+1.5, bx+18, by+8.5], radius=1, fill=col)
    # wifi dot cluster
    for i, r in enumerate((2, 3.3, 4.6)):
        d.ellipse([W-52-i*0, 7, W-50, 9], fill=col)

def pill(d, box, color, text, tcolor, fsize=11, fnt=None):
    d.rounded_rectangle(box, radius=(box[3]-box[1])/2, fill=color)
    f = font(fnt or F_SB, fsize)
    tb = d.textbbox((0, 0), text, font=f)
    tw, th = tb[2]-tb[0], tb[3]-tb[1]
    d.text(((box[0]+box[2])/2 - tw/2 - tb[0], (box[1]+box[3])/2 - th/2 - tb[1]),
           text, font=f, fill=tcolor)

# app-icon color table (launcher look: top,bottom,glyph-name) ------------------
ICONS = {
    "applemusic": ((255, 100, 121), (242, 36, 63), "music"),
    "music":      ((252, 92, 156), (162, 60, 253), "record-vinyl"),
    "appletv":    ((60, 120, 220), (10, 90, 200), "tv"),
    "appstore":   ((40, 170, 255), (10, 108, 245), "bag-shopping"),
    "safari":     ((80, 190, 255), (10, 110, 220), "compass"),
    "settings":   ((170, 170, 178), (108, 108, 118), "gear"),
    "photos":     ((255, 210, 70), (255, 90, 120), "image"),
    "calendar":   ((255, 255, 255), (238, 238, 240), "calendar-days"),
    "clock":      ((70, 72, 78), (12, 12, 14), "clock"),
    "notes":      ((255, 226, 120), (255, 196, 40), "note-sticky"),
    "calculator": ((255, 180, 70), (255, 120, 20), "calculator"),
    "maps":       ((120, 220, 150), (48, 209, 88), "location-dot"),
    "files":      ((80, 180, 255), (20, 120, 230), "folder"),
    "wallet":     ((70, 72, 78), (18, 18, 22), "wallet"),
    "weather":    ((110, 200, 255), (30, 120, 210), "cloud-sun"),
    "books":      ((255, 170, 90), (255, 120, 40), "book"),
    "duskbanner": ((247, 193, 75), (177, 18, 38), None),   # custom swords
    "templedash": ((247, 184, 80), (214, 120, 30), "person-running"),
    "fortfling":  ((240, 120, 70), (200, 70, 40), "chess-rook"),
    "snipit":     ((150, 210, 110), (90, 180, 70), "scissors"),
    "hive":       ((255, 206, 90), (240, 150, 30), "bugs"),
    "camera":     ((120, 122, 128), (40, 40, 46), "camera"),
    "stocks":     ((60, 62, 68), (12, 12, 14), "chart-line"),
}
def icon_for(key, size):
    t, b, g = ICONS[key]
    return app_icon(size, t, b, glyph=g, custom=("duskbanner" if key == "duskbanner" else None))

# ---------------------------------------------------------------- screens

def icon_grid(img, keys, x0, y0, cols, step, isz, labels=None, label_col=(255,255,255,235)):
    d = ImageDraw.Draw(img)
    for i, k in enumerate(keys):
        cx = x0 + (i % cols)*step
        cy = y0 + (i // cols)*step
        if k == "FOLDER_GAMES":
            folder_tile(img, cx, cy, isz, "Games", ["hive","templedash","fortfling","snipit"])
            lab = "Games"
        elif k == "FOLDER_TOOLS":
            folder_tile(img, cx, cy, isz, "Tools", ["camera","settings","maps","clock"])
            lab = "Tools"
        else:
            ic = icon_for(k, isz)
            img.alpha_composite(ic, (int(cx-isz/2), int(cy-isz/2)))
            lab = (labels or {}).get(k, "")
        if lab:
            f = font(F_REG, 11)
            tb = d.textbbox((0, 0), lab, font=f)
            d.text((cx-(tb[2]-tb[0])/2, cy+isz/2+3), lab, font=f, fill=label_col)

def folder_tile(img, cx, cy, isz, title, members):
    # frosted rounded container with a 3x3 mini grid of member icons
    panel = Image.new("RGBA", (isz, isz), (0, 0, 0, 0))
    pm = rounded_mask(isz, isz, int(isz*0.235))
    base = Image.new("RGBA", (isz, isz), (235, 235, 240, 150))
    panel = Image.composite(base, panel, pm)
    mi = int(isz*0.26)
    pad = int(isz*0.11)
    for j, mk in enumerate(members[:4]):
        mx = pad + (j % 2)*(mi+pad*0.6)
        my = pad + (j // 2)*(mi+pad*0.6)
        panel.alpha_composite(icon_for(mk, mi), (int(mx), int(my)))
    img.alpha_composite(panel, (int(cx-isz/2), int(cy-isz/2)))

def dock(img, keys):
    isz = 44
    y = H-52
    # frosted dock bar
    bar = Image.new("RGBA", (W-16, 64), (255, 255, 255, 36))
    bm = rounded_mask(W-16, 64, 24)
    bar.putalpha(bm.point(lambda a: int(a*0.16)))
    img.alpha_composite(bar, (8, H-72))
    n = len(keys)
    gap = (W-16) / n
    for i, k in enumerate(keys):
        cx = 8 + gap*(i+0.5)
        img.alpha_composite(icon_for(k, isz), (int(cx-isz/2), int(y-isz/2)))

def page_dots(img, n, active, y):
    d = ImageDraw.Draw(img)
    gap = 10
    x0 = W/2 - (n-1)*gap/2
    for i in range(n):
        c = (255, 255, 255, 255) if i == active else (255, 255, 255, 90)
        d.ellipse([x0+i*gap-2.2, y-2.2, x0+i*gap+2.2, y+2.2], fill=c)

def screen_home():
    img = screen((38, 44, 74), (12, 14, 30))
    status_bar(img)
    grid = ["applemusic","appletv","appstore","safari",
            "photos","calendar","maps","notes",
            "calculator","weather","books","clock",
            "FOLDER_GAMES","FOLDER_TOOLS","music","wallet"]
    labels = {"applemusic":"Music","appletv":"TV","appstore":"App Store","safari":"Safari",
              "photos":"Photos","calendar":"Calendar","maps":"Maps","notes":"Notes",
              "calculator":"Calc","weather":"Weather","books":"Books","clock":"Clock",
              "music":"iPod","wallet":"Wallet"}
    icon_grid(img, grid, 34, 52, 4, 59, 44, labels=labels)
    page_dots(img, 3, 0, H-88)
    dock(img, ["applemusic","safari","files","settings"])
    return img

def screen_folder(title, members, labels):
    img = screen_home()
    # dim
    dim = Image.new("RGBA", (W, H), (0, 0, 0, 150))
    img.alpha_composite(dim)
    d = ImageDraw.Draw(img)
    f = font(F_SB, 18)
    tb = d.textbbox((0, 0), title, font=f)
    d.text((W/2-(tb[2]-tb[0])/2, 70), title, font=f, fill=(255,255,255,255))
    icon_grid(img, members, 52, 150, 3, 66, 50, labels=labels)
    return img

def screen_games_folder():
    return screen_folder("Games Center",
        ["hive","templedash","fortfling","snipit"],
        {"hive":"Hive Tussle","templedash":"Temple Dash","fortfling":"Fort Fling","snipit":"Snip It"})

def screen_tools_folder():
    return screen_folder("Tools Center",
        ["settings","camera","maps","clock","weather","files"],
        {"settings":"Bluetooth","camera":"Screenshot","maps":"Level","clock":"Benchmark",
         "weather":"Sensors","files":"Files"})

def poster(w, h, top, bottom, title):
    p = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    g = vgrad_fast(w, h, top, bottom).convert("RGBA")
    g.putalpha(rounded_mask(w, h, 8))
    p.alpha_composite(g)
    d = ImageDraw.Draw(p)
    f = font(F_BOLD, 13)
    # wrap title to width
    words = title.split()
    lines, cur = [], ""
    for wd in words:
        t = (cur+" "+wd).strip()
        if d.textlength(t, font=f) > w-12 and cur:
            lines.append(cur); cur = wd
        else:
            cur = t
    lines.append(cur)
    ty = h - 8 - len(lines)*15
    for ln in lines:
        d.text((8, ty), ln, font=f, fill=(255,255,255,240)); ty += 15
    return p

def screen_appletv():
    img = screen((16, 18, 24), (6, 6, 9))
    status_bar(img)
    d = ImageDraw.Draw(img)
    # hero backdrop
    hero = vgrad_fast(W-20, 150, (44, 58, 96), (14, 16, 26)).convert("RGBA")
    hero.putalpha(rounded_mask(W-20, 150, 14))
    img.alpha_composite(hero, (10, 30))
    d.text((22, 44), "FEATURED", font=font(F_SB, 9), fill=(150,170,255,230))
    d.text((22, 56), "Severance", font=font(F_BOLD, 26), fill=(255,255,255,255))
    d.text((22, 90), "Season 2  ·  Apple TV+", font=font(F_REG, 12), fill=(200,205,215,230))
    d.rounded_rectangle([22, 120, 104, 146], radius=13, fill=(255,255,255,255))
    paste_center(img, glyph_img("play", 11, (0,0,0)), 40, 133)
    d.text((52, 125), "Play", font=font(F_SB, 13), fill=(0,0,0,255))
    pill(d, [112, 120, 150, 146], (255,255,255,60), "+", (255,255,255,255), 14)
    # Up Next row label
    d.text((12, 192), "Up Next", font=font(F_SB, 15), fill=(255,255,255,255))
    shelf = [("Ted Lasso",(60,130,90),(20,60,40)), ("Silo",(90,90,110),(30,30,45)),
             ("Foundation",(70,60,120),(25,20,50))]
    x = 12
    for t, a, b in shelf:
        img.alpha_composite(poster(64, 96, a, b, t), (x, 210)); x += 72
    d.text((12, 316), "Movies", font=font(F_SB, 15), fill=(255,255,255,255))
    shelf2 = [("CODA",(120,90,60),(50,35,20)), ("Napoleon",(90,70,60),(35,25,20)),
              ("Argylle",(70,90,120),(25,35,55))]
    x = 12
    for t, a, b in shelf2:
        img.alpha_composite(poster(64, 70, a, b, t), (x, 334)); x += 72
    tab_bar(img, ["Watch Now","Movies","TV","Library"], 0,
            ["play","film","tv","book-bookmark"])
    return img

def tab_bar(img, names, active, glyphs):
    d = ImageDraw.Draw(img)
    bar = Image.new("RGBA", (W, 40), (20, 20, 24, 235))
    img.alpha_composite(bar, (0, H-40))
    n = len(names)
    for i, nm in enumerate(names):
        cx = W/(n)*(i+0.5)
        col = (255,255,255,255) if i == active else (142,142,147,255)
        g = glyph_img(glyphs[i], 15, col[:3])
        paste_center(img, g, cx, H-30)
        f = font(F_REG, 8)
        tb = d.textbbox((0, 0), nm, font=f)
        d.text((cx-(tb[2]-tb[0])/2, H-15), nm, font=f, fill=col)

def screen_appstore():
    img = screen((10, 10, 12), (4, 4, 6))
    status_bar(img)
    d = ImageDraw.Draw(img)
    d.text((12, 34), "App Store", font=font(F_BOLD, 24), fill=(255,255,255,255))
    pill(d, [W-74, 40, W-12, 62], (10, 132, 255, 255), "Connect", (255,255,255,255), 11)
    # Today hero card (Temple Dash, orange)
    card = vgrad_fast(W-24, 150, (247, 184, 80), (214, 110, 26)).convert("RGBA")
    card.putalpha(rounded_mask(W-24, 150, 18))
    img.alpha_composite(card, (12, 72))
    d.text((26, 84), "FEATURED GAME", font=font(F_SB, 9), fill=(255,255,255,220))
    img.alpha_composite(icon_for("templedash", 54), (26, 148))
    d.text((90, 150), "Temple Dash", font=font(F_BOLD, 17), fill=(255,255,255,255))
    d.text((90, 174), "Endless runner", font=font(F_REG, 12), fill=(255,255,255,230))
    pill(d, [W-72, 188, W-24, 210], (255,255,255,255), "GET", (214,110,26,255), 12)
    d.text((12, 236), "Top Games", font=font(F_SB, 16), fill=(255,255,255,255))
    rows = [("fortfling","Fort Fling","Slingshot physics","GET",(10,132,255)),
            ("snipit","Snip It","Rope-cutting puzzle","GET",(10,132,255)),
            ("hive","Hive Tussle","Tile strategy","OPEN",(52,199,89))]
    y = 258
    for k, nm, sub, act, acol in rows:
        cardh = Image.new("RGBA", (W-24, 54), (28, 28, 32, 255))
        cardh.putalpha(rounded_mask(W-24, 54, 12).point(lambda a: int(a)))
        img.alpha_composite(cardh, (12, y))
        img.alpha_composite(icon_for(k, 40), (20, y+7))
        d.text((70, y+10), nm, font=font(F_SB, 14), fill=(255,255,255,255))
        d.text((70, y+28), sub, font=font(F_REG, 11), fill=(142,142,147,255))
        pill(d, [W-70, y+16, W-22, y+38], acol+(255,), act, (255,255,255,255), 11)
        y += 62
    return img

def _cover_sq(sz, a, b):
    g = vgrad_fast(sz, sz, a, b).convert("RGBA")
    d = ImageDraw.Draw(g)
    d.rectangle([0, 0, sz-1, sz-1], outline=(255, 255, 255, 40), width=2)
    # a faint diagonal sheen
    sh = Image.new("L", (sz, sz), 0)
    ImageDraw.Draw(sh).polygon([(0,0),(sz*0.5,0),(0,sz*0.5)], fill=30)
    g = Image.composite(Image.new("RGBA",(sz,sz),(255,255,255,255)), g, sh)
    return g

def _turn(cov, side, depth):
    """Perspective-turn a square cover so its outer edge recedes. depth 0..1."""
    S = cov.width
    w = int(S*(1-0.50*depth))
    inset = int(S*0.26*depth)
    if side > 0:   # right cover: right edge shorter
        dst = [(0,0),(w,inset),(w,S-inset),(0,S)]
    else:          # left cover: left edge shorter
        dst = [(inset,inset if False else inset),(w,0),(w,S),(inset,S-inset)]
        dst = [(inset,inset),(w,0),(w,S),(inset,S-inset)]
    coeffs = _quad_coeffs([(0,0),(S,0),(S,S),(0,S)], dst)
    out = cov.transform((w+2, S), Image.PERSPECTIVE, coeffs, Image.BICUBIC)
    return out

def screen_coverflow():
    LW, LH = 432, 240
    img = vgrad_fast(LW, LH, (14, 14, 18), (0, 0, 0)).convert("RGBA")
    covers = [((200,70,90),(120,30,50)), ((70,110,200),(30,50,120)),
              ((240,190,70),(180,120,20)), ((90,190,140),(30,110,80)),
              ((160,90,200),(90,40,130))]
    S = 118
    midy = 28
    def dimmed(im, dim):
        if dim >= 1.0:
            return im
        r, g, b, al = im.split()
        rgb = Image.merge("RGB", (r, g, b)).point(lambda v: int(v*dim))
        return Image.merge("RGBA", (*rgb.split(), al))
    def place_cov(im, cx, dim):
        im = dimmed(im, dim)
        topy = midy + (S - im.height)/2
        x = cx - im.width/2
        refl = im.transpose(Image.FLIP_TOP_BOTTOM)
        grad = Image.new("L", (1, refl.height))
        for yy in range(refl.height):
            grad.putpixel((0, yy), max(0, int(70*(1 - yy/(refl.height*0.45)))))
        grad = grad.resize(refl.size)
        refl = Image.merge("RGBA", (*refl.convert("RGB").split(),
                                    Image.composite(grad, Image.new("L", refl.size, 0), refl.split()[-1])))
        img.alpha_composite(im, (int(x), int(topy)))
        img.alpha_composite(refl, (int(x), int(topy + im.height + 2)))
    # far -> near
    place_cov(_turn(_cover_sq(S, *covers[0]), -1, 1.0), LW/2-178, 0.42)
    place_cov(_turn(_cover_sq(S, *covers[4]),  1, 1.0), LW/2+178, 0.42)
    place_cov(_turn(_cover_sq(S, *covers[1]), -1, 0.62), LW/2-108, 0.62)
    place_cov(_turn(_cover_sq(S, *covers[3]),  1, 0.62), LW/2+108, 0.62)
    place_cov(_cover_sq(S, *covers[2]), LW/2, 1.0)
    d = ImageDraw.Draw(img)
    for tx, ty, s, c, f in [("Random Access Memories", LH-36, 14, (255,255,255,255), F_SB),
                            ("Daft Punk", LH-18, 12, (170,170,176,255), F_REG)]:
        fo = font(f, s)
        tb = d.textbbox((0,0), tx, font=fo)
        d.text((LW/2-(tb[2]-tb[0])/2, ty), tx, font=fo, fill=c)
    return img  # 432x240 landscape

def screen_music():
    img = screen((60, 16, 24), (20, 6, 10))
    status_bar(img)
    d = ImageDraw.Draw(img)
    art = vgrad_fast(180, 180, (255, 90, 110), (200, 24, 50)).convert("RGBA")
    art.putalpha(rounded_mask(180, 180, 16))
    paste_center(img, art, W/2, 150)
    g = glyph_img("music", 60, (255, 255, 255))
    paste_center(img, g, W/2, 150)
    d.text((30, 258), "Instant Crush", font=font(F_BOLD, 20), fill=(255,255,255,255))
    d.text((30, 284), "Daft Punk \u2014 Random Access Memories", font=font(F_REG, 12), fill=(255,190,200,255))
    # scrubber
    d.rounded_rectangle([30, 318, W-30, 322], radius=2, fill=(255,255,255,70))
    d.rounded_rectangle([30, 318, 120, 322], radius=2, fill=(255,255,255,255))
    d.ellipse([116, 314, 124, 326], fill=(255,255,255,255))
    # transport
    for i, gph in enumerate(["backward-step","pause","forward-step"]):
        paste_center(img, glyph_img(gph, 26 if i == 1 else 20, (255,255,255)), W/2-60+i*60, 370)
    return img

def game_screen(top, bottom, draw_fn, title):
    img = screen(top, bottom)
    status_bar(img)
    d = ImageDraw.Draw(img)
    draw_fn(img, d)
    d.text((10, 26), title, font=font(F_SB, 13), fill=(255,255,255,235))
    return img

def _templedash(img, d):
    # 3-lane perspective runner
    d.polygon([(W/2-70,H),(W/2+70,H),(W/2+30,120),(W/2-30,120)], fill=(70,60,45,255))
    for lx in (-1,0,1):
        d.line([(W/2+lx*23,120),(W/2+lx*70,H)], fill=(120,100,70,255), width=2)
    # coins
    for cy,lx in ((300,-1),(250,0),(210,1),(340,0)):
        s = 8*(cy/H+0.4)
        d.ellipse([W/2+lx*40-s,cy-s,W/2+lx*40+s,cy+s], fill=(255,210,70,255))
    # runner
    paste_center(img, glyph_img("person-running", 40, (240,230,220)), W/2, 360)
    # obstacle
    d.rounded_rectangle([W/2+30,250,W/2+62,275], radius=3, fill=(160,60,50,255))

def _fortfling(img, d):
    d.rectangle([0,H-60,W,H], fill=(80,150,90,255))
    # slingshot
    d.line([(40,H-60),(40,320)], fill=(120,80,40,255), width=5)
    # blocks fort
    for i in range(3):
        d.rectangle([150+i*22,H-110,168+i*22,H-60], fill=(200,160,90,255), outline=(120,90,40,255))
    d.rectangle([150,H-130,212,H-112], fill=(200,160,90,255), outline=(120,90,40,255))
    # target + projectile + trajectory
    paste_center(img, glyph_img("star", 18, (60,200,90)), 180, H-150)
    d.ellipse([44,312,64,332], fill=(220,70,40,255))
    for i in range(8):
        px=60+i*16; py=320-i*10+i*i*1.3
        d.ellipse([px-2,py-2,px+2,py+2], fill=(255,255,255,120))

def _snipit(img, d):
    d.line([(W/2,70),(W/2-10,180)], fill=(180,140,90,255), width=3)
    d.line([(W/2,70),(W/2+40,170)], fill=(180,140,90,255), width=3)
    paste_center(img, glyph_img("candy-cane", 26, (255,120,140)), W/2+15, 190)
    # scissors cutting
    paste_center(img, glyph_img("scissors", 30, (150,210,110)), W/2-40, 150)
    # goal cup
    d.rounded_rectangle([W/2-24,330,W/2+24,360], radius=6, fill=(90,180,70,255))
    for sx in (-50,0,50):
        paste_center(img, glyph_img("star", 14, (255,210,70)), W/2+sx, 260)

def screen_templedash(): return game_screen((110,150,200),(40,70,120), _templedash, "Temple Dash")
def screen_fortfling():  return game_screen((150,200,235),(90,150,200), _fortfling, "Fort Fling")
def screen_snipit():     return game_screen((180,220,245),(120,180,220), _snipit, "Snip It")

# ---------------------------------------------------------------- device frame

BODY = {
    "spacegray": ((92, 96, 101), (54, 56, 60)),
    "silver":    ((228, 230, 232), (188, 190, 194)),
    "gold":      ((233, 213, 180), (205, 180, 142)),
    "pink":      ((245, 180, 186), (226, 138, 150)),
    "blue":      ((120, 170, 215), (70, 120, 180)),
    "green":     ((150, 205, 165), (96, 170, 120)),
    "red":       ((214, 64, 72), (170, 32, 44)),
    "yellow":    ((245, 214, 96), (226, 184, 56)),
}

def ipod(screen_img, color="spacegray", scale=1.0, landscape=False):
    """Build an iPod nano 7G front at 2x, screen composited in."""
    k = 2  # device supersample
    sw, sh = W*k, H*k
    if landscape:
        screen_img = screen_img.rotate(90, expand=True)  # landscape scene -> portrait slot
    scr = screen_img.resize((sw, sh), Image.LANCZOS).convert("RGBA")
    # body dims around the screen
    bezel_x, bezel_top, bezel_bottom = 16*k, 16*k, 70*k
    bw = sw + bezel_x*2
    bh = sh + bezel_top + bezel_bottom
    body = Image.new("RGBA", (bw, bh), (0, 0, 0, 0))
    top, bot = BODY[color]
    alu = vgrad_fast(bw, bh, top, bot).convert("RGBA")
    alu.putalpha(rounded_mask(bw, bh, int(42*k)))
    body.alpha_composite(alu)
    bd = ImageDraw.Draw(body)
    # edge highlight
    bd.rounded_rectangle([1, 1, bw-2, bh-2], radius=int(42*k), outline=(255,255,255,70), width=max(1,k))
    # black glass front inset
    glass = Image.new("RGBA", (bw-6*k, bh-6*k), (8, 8, 10, 255))
    glass.putalpha(rounded_mask(bw-6*k, bh-6*k, int(38*k)))
    body.alpha_composite(glass, (3*k, 3*k))
    # screen
    body.alpha_composite(scr, (bezel_x, bezel_top))
    # subtle screen border
    bd.rounded_rectangle([bezel_x-1, bezel_top-1, bezel_x+sw, bezel_top+sh], radius=3, outline=(40,40,44,255), width=max(1,k))
    # home button
    hbcx, hbcy = bw//2, bezel_top+sh+ (bezel_bottom//2)
    r = 20*k
    bd.ellipse([hbcx-r, hbcy-r, hbcx+r, hbcy+r], fill=(20,20,22,255), outline=lerp(top,(255,255,255),0.3)+(255,), width=max(1,k))
    rr = r*0.5
    bd.rounded_rectangle([hbcx-rr, hbcy-rr, hbcx+rr, hbcy+rr], radius=int(rr*0.3), outline=(90,90,95,255), width=max(1,k))
    if landscape:
        body = body.rotate(-90, expand=True, resample=Image.BICUBIC)
    if scale != 1.0:
        body = body.resize((int(body.width*scale), int(body.height*scale)), Image.LANCZOS)
    return body

def tilt(dev, deg, persp=0.0):
    """Rotate; optional mild horizontal 3D perspective (persp 0..0.3)."""
    if persp:
        w, h = dev.size
        dx = int(w*persp)
        coeffs = _quad_coeffs(
            [(0,0),(w,0),(w,h),(0,h)],
            [(dx,int(h*persp*0.4)),(w,0),(w,h),(dx,h-int(h*persp*0.4))])
        dev = dev.transform((w,h), Image.PERSPECTIVE, coeffs, Image.BICUBIC)
    if deg:
        dev = dev.rotate(deg, expand=True, resample=Image.BICUBIC)
    return dev

def _quad_coeffs(src, dst):
    import numpy
    A = []
    for (sx, sy), (dx, dy) in zip(dst, src):
        A.append([dx, dy, 1, 0, 0, 0, -sx*dx, -sx*dy])
        A.append([0, 0, 0, dx, dy, 1, -sy*dx, -sy*dy])
    A = numpy.array(A, dtype=float)
    B = numpy.array(src, dtype=float).reshape(8)
    res = numpy.linalg.solve(A, B)
    return res.tolist()

def shadow(slide, dev, x, y, blur=18, alpha=120):
    sh = Image.new("RGBA", slide.size, (0, 0, 0, 0))
    m = dev.split()[3].point(lambda a: int(a*alpha/255))
    sh.paste((0, 0, 0), (x+6, y+14), m)
    sh = sh.filter(ImageFilter.GaussianBlur(blur))
    slide.alpha_composite(sh)

# ---------------------------------------------------------------- slides

SW, SH = 1600, 1000  # final slide size

def new_slide(top, bottom):
    return vgrad_fast(SW*SS, SH*SS, top, bottom).convert("RGBA")

def headline(slide, x, y, title, sub, dark_bg=True, align="left", tsize=72, ssize=30):
    d = ImageDraw.Draw(slide)
    tcol = (245,245,247,255) if dark_bg else (29,29,31,255)
    scol = (170,170,176,255) if dark_bg else (110,110,118,255)
    ft = font(F_BOLD, tsize*SS)
    fs = font(F_LIGHT, ssize*SS)
    nlines = title.count("\n") + 1
    ox = 0
    if align == "center":
        tb = d.textbbox((0,0), title, font=ft)
        ox = -(tb[2]-tb[0])/2
    d.multiline_text((x*SS+ox, y*SS), title, font=ft, fill=tcol, spacing=int(tsize*0.18*SS), align=align)
    if sub:
        sub_y = y + tsize*1.2*nlines + 8
        sb = d.textbbox((0,0), sub, font=fs)
        sx = -(sb[2]-sb[0])/2 if align == "center" else 0
        d.text((x*SS+sx, sub_y*SS), sub, font=fs, fill=scol)

def place(slide, dev, cx, cy):
    shadow(slide, dev, int(cx-dev.width/2), int(cy-dev.height/2))
    slide.alpha_composite(dev, (int(cx-dev.width/2), int(cy-dev.height/2)))

def finish(slide, name):
    out = slide.convert("RGB").resize((SW, SH), Image.LANCZOS)
    out.save(OUT / name, "PNG")
    print("wrote", OUT / name)

def S(fn):  # render screen at device scale
    return fn()

def slide_hero():
    s = new_slide((26, 28, 40), (8, 9, 16))
    dev = tilt(ipod(S(screen_home), "spacegray"), 8, 0.06)
    dev = dev.resize((int(dev.width*1.15*SS/2), int(dev.height*1.15*SS/2)), Image.LANCZOS)
    place(s, dev, SW*SS*0.72, SH*SS*0.52)
    headline(s, 90, 300, "Darwin", "The iPod nano, reimagined.", True, tsize=130, ssize=40)
    finish(s, "01-hero.png")

def slide_folders():
    s = new_slide((245, 245, 247), (228, 228, 232))
    d1 = tilt(ipod(S(screen_games_folder), "silver"), 10, 0.05)
    d2 = tilt(ipod(S(screen_tools_folder), "gold"), -10, 0.05)
    d1 = d1.resize((int(d1.width*0.92*SS/2), int(d1.height*0.92*SS/2)), Image.LANCZOS)
    d2 = d2.resize((int(d2.width*0.92*SS/2), int(d2.height*0.92*SS/2)), Image.LANCZOS)
    place(s, d2, SW*SS*0.66, SH*SS*0.60)
    place(s, d1, SW*SS*0.40, SH*SS*0.52)
    headline(s, 90, 80, "Everything in its place.", "App folders, the iOS way \u2014 Games Center and Tools Center.", False, tsize=58, ssize=28)
    finish(s, "02-folders.png")

def slide_appletv():
    s = new_slide((4, 4, 8), (0, 0, 0))
    dev = ipod(S(screen_appletv), "blue")
    dev = dev.resize((int(dev.width*1.12*SS/2), int(dev.height*1.12*SS/2)), Image.LANCZOS)
    place(s, dev, SW*SS*0.30, SH*SS*0.52)
    headline(s, 720, 360, "Apple TV.", "A streaming storefront \u2014 trailers, art and your own library.", True, tsize=90, ssize=30)
    finish(s, "03-appletv.png")

def slide_appstore():
    s = new_slide((20, 20, 26), (6, 6, 10))
    dev = tilt(ipod(S(screen_appstore), "red"), -9, 0.07)
    dev = dev.resize((int(dev.width*1.08*SS/2), int(dev.height*1.08*SS/2)), Image.LANCZOS)
    place(s, dev, SW*SS*0.70, SH*SS*0.54)
    headline(s, 90, 380, "A store,\nbuilt in.", "Install apps over Bluetooth tethering, straight from GitHub.", True, tsize=86, ssize=28)
    finish(s, "04-appstore.png")

def slide_games():
    s = new_slide((246, 246, 248), (226, 230, 236))
    specs = [(screen_fortfling, "pink", -16, 0.44, SW*SS*0.26, SH*SS*0.60),
             (screen_snipit, "green", 14, 0.44, SW*SS*0.74, SH*SS*0.60),
             (screen_templedash, "yellow", 0, 0.52, SW*SS*0.50, SH*SS*0.50)]
    for fn, col, deg, sc, cx, cy in specs:
        dev = tilt(ipod(S(fn), col), deg, 0.04)
        dev = dev.resize((int(dev.width*sc*SS/2), int(dev.height*sc*SS/2)), Image.LANCZOS)
        place(s, dev, cx, cy)
    headline(s, SW/2, 70, "Game on.", "Temple Dash. Fort Fling. Snip It. Built in, ready to play.", False, align="center", tsize=62, ssize=28)
    finish(s, "05-games.png")

def slide_coverflow():
    s = new_slide((6, 6, 10), (0, 0, 0))
    dev = ipod(S(screen_coverflow), "spacegray", landscape=True)
    dev = dev.resize((int(dev.width*1.15*SS/2), int(dev.height*1.15*SS/2)), Image.LANCZOS)
    place(s, dev, SW*SS*0.52, SH*SS*0.60)
    headline(s, SW/2, 70, "Cover Flow is back.", "Turn it sideways. Flick through your albums \u2014 smooth, layered, alive.", True, align="center", tsize=56, ssize=26)
    finish(s, "06-coverflow.png")

def slide_icons():
    s = new_slide((24, 20, 16), (8, 6, 6))
    # zoomed cluster of highlighted icons
    keys = [("duskbanner","Duskbanner"),("applemusic","Music"),("appletv","TV"),
            ("appstore","App Store"),("templedash","Temple Dash"),("snipit","Snip It")]
    isz = 150*SS
    x0, y0, step = int(SW*SS*0.40), int(SH*SS*0.28), int(isz*1.3)
    d = ImageDraw.Draw(s)
    for i,(k,lab) in enumerate(keys):
        cx = x0 + (i%3)*step
        cy = y0 + (i//3)*step
        ic = icon_for(k, isz)
        s.alpha_composite(ic, (int(cx), int(cy)))
        f = font(F_REG, 18*SS)
        tb = d.textbbox((0,0), lab, font=f)
        d.text((cx+isz/2-(tb[2]-tb[0])/2, cy+isz+8*SS), lab, font=f, fill=(210,210,214,255))
    headline(s, 90, 150, "Crafted to\nthe pixel.", None, True, tsize=72)
    finish(s, "07-icons.png")

def slide_lineup():
    s = new_slide((16, 18, 26), (4, 5, 9))
    cols = ["red","gold","green","blue","pink","silver","spacegray"]
    n = len(cols)
    for i, c in enumerate(cols):
        dev = ipod(S(screen_home), c)
        sc = 0.52*SS/2
        dev = dev.resize((int(dev.width*sc), int(dev.height*sc)), Image.LANCZOS)
        cx = SW*SS*(0.13 + 0.74*i/(n-1))
        cy = SH*SS*0.56 + (abs(i-(n-1)/2))*6*SS
        place(s, dev, cx, cy)
    headline(s, SW/2, 80, "Darwin. For every nano.", "One OS. Every color.", True, align="center", tsize=58, ssize=28)
    finish(s, "08-lineup.png")

def main():
    slide_hero()
    slide_folders()
    slide_appletv()
    slide_appstore()
    slide_games()
    slide_coverflow()
    slide_icons()
    slide_lineup()
    print("done ->", OUT)

if __name__ == "__main__":
    main()
