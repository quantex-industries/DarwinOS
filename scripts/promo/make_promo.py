"""Build Darwin's promo images (docs/promo) from preview screenshots.

    py -3.12 scripts/promo/make_promo.py <screens-dir> <product-photo>

<screens-dir> holds the Darwin-Preview captures named below; <product-photo>
is the iPod nano 7G front photo whose screen gets replaced (its screen sits at
SCREEN_IN_PHOTO). Output: hero.png, feature-*.png, gallery.png, coverflow.png.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

OUT = Path(__file__).resolve().parents[2] / "docs" / "promo"
SCREEN_IN_PHOTO = (271, 127, 358, 283)       # x0, y0, x1, y1 in the 576x459 photo
CROP_PHOTO = (190, 20, 438, 459)             # front iPod + EarPods; leaves out the back panel
SS = 4                                       # supersampling for the drawn frames

INK = (29, 29, 31)
GRAY = (110, 110, 115)
PAPER = (245, 245, 247)
WHITE = (255, 255, 255)
FONTS = Path("C:/Windows/Fonts")


def font(weight: str, size: int) -> ImageFont.FreeTypeFont:
    name = {"bold": "segoeuib.ttf", "semibold": "seguisb.ttf", "regular": "segoeui.ttf",
            "light": "segoeuil.ttf"}[weight]
    return ImageFont.truetype(str(FONTS / name), size)


def text_center(d, cx, y, s, f, fill):
    w = d.textlength(s, font=f)
    d.text((cx - w / 2, y), s, font=f, fill=fill)


def wrap(d, s, f, width):
    lines, cur = [], ""
    for word in s.split():
        t = (cur + " " + word).strip()
        if d.textlength(t, font=f) <= width:
            cur = t
        else:
            lines.append(cur)
            cur = word
    if cur:
        lines.append(cur)
    return lines


# ---- a drawn iPod nano (7th generation proportions) ------------------------------
def nano(screen: Image.Image, sw: int, landscape: bool = False, sheen_alpha: int = 18) -> Image.Image:
    """Silver nano front with `screen` (240x432) set into it; sw = screen width px."""
    if landscape:   # the capture is the panel's portrait buffer; turn the whole iPod
        return nano(screen, sw, sheen_alpha=0).rotate(90, expand=True, resample=Image.BICUBIC)
    s = sw * SS
    sh = round(s * 432 / 240)
    w, top, bottom = round(s * 1.287), round(s * 0.172), round(s * 0.56)
    side = (w - s) // 2
    h = top + sh + bottom
    pad = round(s * 0.12)                            # room for the shadow
    img = Image.new("RGBA", (w + 2 * pad, h + 2 * pad), (0, 0, 0, 0))
    # soft contact shadow
    sh_layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ImageDraw.Draw(sh_layer).rounded_rectangle((pad + s * 0.04, pad + s * 0.10, pad + w - s * 0.04, pad + h + s * 0.02),
                                               radius=s * 0.16, fill=(0, 0, 0, 70))
    img = Image.alpha_composite(img, sh_layer.filter(ImageFilter.GaussianBlur(s * 0.06)))
    d = ImageDraw.Draw(img)
    r = s * 0.15
    box = (pad, pad, pad + w, pad + h)
    d.rounded_rectangle(box, radius=r, fill=(198, 200, 204))                       # aluminium edge
    e = max(2, round(s * 0.018))
    d.rounded_rectangle((box[0] + e, box[1] + e, box[2] - e, box[3] - e), radius=r - e, fill=(236, 237, 239))
    e2 = e + max(2, round(s * 0.012))
    d.rounded_rectangle((box[0] + e2, box[1] + e2, box[2] - e2, box[3] - e2), radius=r - e2, fill=(250, 250, 251))
    # screen: black border, then the UI
    sx, sy = pad + side, pad + top
    b = max(2, round(s * 0.012))
    d.rectangle((sx - b, sy - b, sx + s + b, sy + sh + b), fill=(12, 12, 14))
    img.paste(screen.convert("RGB").resize((s, sh), Image.LANCZOS), (sx, sy))
    # Home button with its rounded-square glyph
    cx, cy, br = pad + w / 2, sy + sh + bottom * 0.5, s * 0.115
    d.ellipse((cx - br, cy - br, cx + br, cy + br), fill=(236, 237, 239), outline=(205, 207, 211), width=max(2, round(s * 0.01)))
    q = br * 0.42
    d.rounded_rectangle((cx - q, cy - q, cx + q, cy + q), radius=q * 0.35, outline=(170, 172, 177), width=max(2, round(s * 0.008)))
    # glass sheen across the screen
    sheen = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ImageDraw.Draw(sheen).polygon([(sx, sy), (sx + s * 0.55, sy), (sx, sy + sh * 0.38)], fill=(255, 255, 255, sheen_alpha))
    img = Image.alpha_composite(img, sheen)
    return img.resize((img.width // SS, img.height // SS), Image.LANCZOS)


# ---- the hero: the product photo with Darwin on its screen ------------------------
def hero(photo: Path, home: Image.Image) -> None:
    src = Image.open(photo).convert("RGB")
    k = 4
    big = src.resize((src.width * k, src.height * k), Image.LANCZOS)
    x0, y0, x1, y1 = (v * k for v in SCREEN_IN_PHOTO)
    big.paste(home.convert("RGB").resize((x1 - x0, y1 - y0), Image.LANCZOS), (x0, y0))
    shot = big.crop(tuple(v * k for v in CROP_PHOTO))

    W, H = 2400, 1300
    canvas = Image.new("RGB", (W, H), WHITE)
    target_h = H - 40
    shot = shot.resize((round(shot.width * target_h / shot.height), target_h), Image.LANCZOS)
    # fade the photo's edges into the white page so it has no visible box
    mask = Image.new("L", shot.size, 255)
    md = ImageDraw.Draw(mask)
    f = round(shot.width * 0.22)
    for i in range(f):
        a = round(255 * (i / f) ** 1.6)
        md.line([(i, 0), (i, shot.height)], fill=a)
        md.line([(shot.width - 1 - i, 0), (shot.width - 1 - i, shot.height)], fill=a)
    top = Image.new("L", shot.size, 255)
    td = ImageDraw.Draw(top)
    for i in range(round(shot.height * 0.12)):
        td.line([(0, i), (shot.width, i)], fill=round(255 * i / (shot.height * 0.12)))
    from PIL import ImageChops
    mask = ImageChops.multiply(mask, top)
    canvas.paste(shot, (W - shot.width - 120, 40), mask)
    d = ImageDraw.Draw(canvas)
    x = 150
    d.text((x, 360), "Darwin", font=font("semibold", 54), fill=(191, 72, 0))
    d.text((x, 430), "iPod nano.", font=font("bold", 132), fill=INK)
    d.text((x, 580), "Reimagined.", font=font("bold", 132), fill=INK)
    sub = ("A modern Home Screen, Control Center, a Liquid Glass music player "
           "and phone tethering for the iPod nano you already own.")
    y = 780
    for line in wrap(d, sub, font("regular", 44), 1050):
        d.text((x, y), line, font=font("regular", 44), fill=GRAY)
        y += 62
    d.text((x, H - 90), "Darwin is an independent project. Not affiliated with or endorsed by Apple Inc.",
           font=font("regular", 24), fill=(160, 160, 165))
    canvas.save(OUT / "hero.png", optimize=True)


# ---- feature tiles ------------------------------------------------------------------
FEATURES = [
    ("lock", "static_shots/01_lock.png", "Lock Screen", "Big, bold time over your wallpaper,", "with music right where you need it."),
    ("home", "static_shots/02_home_page1.png", "Home Screen", "Widgets, a Dock and icons laid out", "like the iPhone in your pocket."),
    ("control", "cc_home/01_cc_home.png", "Control Center", "Music, brightness and Bluetooth.", "One swipe down, anywhere."),
    ("library", "library_tour/03_after_swipe2.png", "App Library", "Every app, sorted for you.", "Add any of them to Home."),
    ("games", "library_tour/05_games_folder.png", "Game Center", "All your games in one place.", "Pick one and play."),
    ("music", "itunes-it_np/01_nowplaying.png", "Music", "A Liquid Glass player with", "big artwork and lyrics."),
    ("lyrics", "itunes-it_ly/02_lyrics_later.png", "Lyrics", "Tap the artwork. Words follow", "along, line by line."),
    ("phone", "nn_phone/02_pair_phone.png", "Personal Hotspot", "Pair your phone over Bluetooth", "and browse with Safari."),
]


def feature(img: Image.Image, title: str, l1: str, l2: str, w=900, h=1200, bg=PAPER) -> Image.Image:
    tile = Image.new("RGB", (w, h), bg)
    d = ImageDraw.Draw(tile)
    text_center(d, w / 2, 70, title, font("bold", 66), INK)
    text_center(d, w / 2, 165, l1, font("regular", 34), GRAY)
    text_center(d, w / 2, 210, l2, font("regular", 34), GRAY)
    dev = nano(img, 380)
    tile.paste(dev, ((w - dev.width) // 2, h - dev.height + 60), dev)
    return tile


def main() -> None:
    screens, photo = Path(sys.argv[1]), Path(sys.argv[2])
    OUT.mkdir(parents=True, exist_ok=True)
    find = lambda rel: screens / rel
    hero(photo, Image.open(find("static_shots/02_home_page1.png")))
    tiles = []
    for key, fname, title, l1, l2 in FEATURES:
        t = feature(Image.open(find(fname)), title, l1, l2)
        t.save(OUT / f"feature-{key}.png", optimize=True)
        tiles.append(t)
    # 4 x 2 gallery
    g = Image.new("RGB", (4 * 900 + 5 * 30, 2 * 1200 + 3 * 30), WHITE)
    for i, t in enumerate(tiles):
        g.paste(t, (30 + (i % 4) * 930, 30 + (i // 4) * 1230))
    g.resize((g.width // 2, g.height // 2), Image.LANCZOS).save(OUT / "gallery.png", optimize=True)
    # Cover Flow, landscape, on black
    cf = Image.open(find("itunes-it_cf_mid/02_mid2.png"))
    W, H = 2400, 1100
    c = Image.new("RGB", (W, H), (0, 0, 0))
    d = ImageDraw.Draw(c)
    text_center(d, W / 2, 80, "Cover Flow is back.", font("bold", 84), WHITE)
    text_center(d, W / 2, 200, "Turn iPod nano on its side to flip through your albums.", font("regular", 40), (161, 161, 166))
    dev = nano(cf, 420, landscape=True)
    c.paste(dev, ((W - dev.width) // 2, 300 + (H - 300 - dev.height) // 2), dev)
    c.save(OUT / "coverflow.png", optimize=True)
    print("wrote", sorted(p.name for p in OUT.iterdir()))


if __name__ == "__main__":
    main()
