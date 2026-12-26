#!/usr/bin/env python3
"""
sync-music.py - copy a PC music folder onto the iPod nano 7G for the
NanoApps "iTunes" app (apps/itunes, SBID hb.itunes) and build the library
index the app reads, so the device never has to parse ID3 tags itself.

What it does (re-runnable, incremental):

  1. Collects *.mp3 from the source folders (default: %USERPROFILE%\\Music\\music
     recursively, plus loose *.mp3 directly in %USERPROFILE%\\Music). *.flac files
     are transcoded to MP3 with ffmpeg (VBR ~190 kbit/s) into a local cache when
     ffmpeg is on PATH (disable with --no-flac).
  2. Copies them to <iPod>\\Music\\ keeping the original file names. A file that
     is already there with the same size is skipped.
  3. Reads ID3v1/ID3v2.2/2.3/2.4 tags (title, artist, album, album artist, track
     number, APIC artwork) and walks the MPEG frames for an exact duration.
  4. Writes, under <iPod>\\Music\\:
        library.idx           plain-text index (format below)
        Artwork\\<n>.565       200x200 RGB565 little-endian cover (80000 bytes)
        Artwork\\thumbs.bin    "THM1" u32 count u16 w u16 h + count*w*h*2 RGB565
        Lyrics\\<n>.lrc       lyrics of the n-th track in library.idx (0-based):
                              "[mm:ss.xx]line" when timed, plain lines otherwise
     Lyrics come from the files' own ID3 USLT tags. With --fetch-lyrics, tracks
     without them are looked up on lrclib.net (artist, title, album, duration
     are sent; answers are cached in %LOCALAPPDATA%\\DarwinMusicSync\\lyrics).
     Artwork needs Pillow (pip install pillow); without it, tracks simply have
     no artwork.

It never touches iPod_Control (the native iTunes database) and never deletes
anything on the iPod unless --prune is given (then it removes *.mp3 in
\\Music that are not in the sources).

library.idx format (UTF-8, LF line ends, TAB separated):
    ITUNESIDX<TAB>1<TAB><track count>
    T<TAB>file<TAB>title<TAB>artist<TAB>album<TAB>album_artist<TAB>track_no
     <TAB>duration_ms<TAB>sample_rate<TAB>channels<TAB>art_id
`file` is relative to /Music. Display strings are folded to printable ASCII
(the device fonts are ASCII-only); `file` keeps the real name. art_id is -1
when the track has no artwork.

Usage:
    py -3 sync-music.py                      # auto-detect the iPod drive
    py -3 sync-music.py --dest E:\\           # explicit iPod root
    py -3 sync-music.py --dry-run            # report only
    py -3 sync-music.py --out-local C:\\tmp\\ipod   # build into a local folder
"""

import argparse
import hashlib
import json
import re
import urllib.parse
import urllib.request
import os
import shutil
import string
import struct
import subprocess
import sys
import tempfile
import unicodedata
from pathlib import Path

try:
    from PIL import Image
    import io
    HAVE_PIL = True
except Exception:  # pragma: no cover
    HAVE_PIL = False

ART_SIZE = 200
THUMB_SIZE = 44
INDEX_MAGIC = "ITUNESIDX"
INDEX_VERSION = 1

# --------------------------------------------------------------------------
# text helpers

_FOLD = {
    "\u2018": "'", "\u2019": "'", "\u201a": "'", "\u201b": "'", "\u2032": "'",
    "\u201c": '"', "\u201d": '"', "\u201e": '"', "\u2033": '"',
    "\u2013": "-", "\u2014": "-", "\u2212": "-", "\u2010": "-", "\u2011": "-",
    "\u2026": "...", "\u00a0": " ", "\u00df": "ss", "\u00e6": "ae", "\u00c6": "AE",
    "\u00f8": "o", "\u00d8": "O", "\u0153": "oe", "\u0152": "OE", "\u0142": "l",
    "\u0141": "L", "\u0111": "d", "\u0110": "D", "\u00f0": "d", "\u00de": "Th",
    "\u00fe": "th", "\u00d7": "x", "\u2022": "-", "\u00b7": "-", "\u3000": " ",
}


def fold_ascii(s):
    """Printable ASCII for the device's Montserrat fonts."""
    if not s:
        return ""
    out = []
    for ch in s:
        if ch in _FOLD:
            out.append(_FOLD[ch])
            continue
        if 32 <= ord(ch) < 127:
            out.append(ch)
            continue
        if ch in "\t\r\n":
            out.append(" ")
            continue
        dec = unicodedata.normalize("NFKD", ch)
        base = "".join(c for c in dec if 32 <= ord(c) < 127)
        out.append(base)
    res = " ".join("".join(out).split())
    return res


def clean_field(s, fallback):
    s = fold_ascii(s).strip()
    return s if s else fallback


# --------------------------------------------------------------------------
# ID3 parsing

def _syncsafe(b):
    return (b[0] << 21) | (b[1] << 14) | (b[2] << 7) | b[3]


def _unsync(data):
    return data.replace(b"\xff\x00", b"\xff")


def _decode_text(data):
    if not data:
        return ""
    enc = data[0]
    raw = data[1:]
    try:
        if enc == 0:
            txt = raw.decode("latin-1")
        elif enc == 1:
            txt = raw.decode("utf-16")
        elif enc == 2:
            txt = raw.decode("utf-16-be")
        else:
            txt = raw.decode("utf-8", errors="replace")
    except Exception:
        txt = raw.decode("latin-1", errors="replace")
    # multiple values are NUL separated (v2.4) - keep the first
    txt = txt.split("\x00")[0]
    return txt.strip()


def _split_terminated(data, enc):
    """Split a NUL-terminated string (encoding-aware); return (str_bytes, rest)."""
    if enc in (1, 2):
        i = 0
        while i + 1 < len(data):
            if data[i] == 0 and data[i + 1] == 0:
                return data[:i], data[i + 2:]
            i += 2
        return data, b""
    i = data.find(b"\x00")
    if i < 0:
        return data, b""
    return data[:i], data[i + 1:]


def parse_apic(data, v22):
    if len(data) < 4:
        return None
    enc = data[0]
    if v22:
        rest = data[4:]               # enc, 3-byte image format, pic type
        _, rest = _split_terminated(rest, enc)
        return rest
    i = data.find(b"\x00", 1)          # MIME is latin-1, NUL terminated
    if i < 0:
        return None
    rest = data[i + 1:]
    if not rest:
        return None
    ptype = rest[0]
    rest = rest[1:]
    _, rest = _split_terminated(rest, enc)
    return (ptype, rest)


def parse_id3v2(buf):
    """Return (tag_size_including_header, fields dict, picture bytes or None)."""
    fields = {}
    pictures = []
    if len(buf) < 10 or buf[:3] != b"ID3":
        return 0, fields, None
    ver = buf[3]
    flags = buf[5]
    size = _syncsafe(buf[6:10])
    total = 10 + size + (10 if (flags & 0x10) else 0)
    body = buf[10:10 + size]
    if ver < 4 and (flags & 0x80):
        body = _unsync(body)
    pos = 0
    if flags & 0x40 and ver >= 3:      # extended header
        if ver == 3:
            ext = struct.unpack(">I", body[0:4])[0] + 4
        else:
            ext = _syncsafe(body[0:4])
        pos = ext
    v22 = ver == 2
    hdr_len = 6 if v22 else 10
    while pos + hdr_len <= len(body):
        if v22:
            fid = body[pos:pos + 3].decode("latin-1", "replace")
            fsz = (body[pos + 3] << 16) | (body[pos + 4] << 8) | body[pos + 5]
            fflags = 0
        else:
            fid = body[pos:pos + 4].decode("latin-1", "replace")
            if ver == 4:
                fsz = _syncsafe(body[pos + 4:pos + 8])
            else:
                fsz = struct.unpack(">I", body[pos + 4:pos + 8])[0]
            fflags = (body[pos + 8] << 8) | body[pos + 9]
        if not fid.strip("\x00") or fsz <= 0:
            break
        data = body[pos + hdr_len:pos + hdr_len + fsz]
        pos += hdr_len + fsz
        if ver == 4 and fflags:
            if fflags & 0x0001:        # data length indicator
                data = data[4:]
            if fflags & 0x0002:        # frame-level unsync
                data = _unsync(data)
            if fflags & 0x000C:        # compressed/encrypted: skip
                continue
        if fid in ("TIT2", "TT2"):
            fields.setdefault("title", _decode_text(data))
        elif fid in ("TPE1", "TP1"):
            fields.setdefault("artist", _decode_text(data))
        elif fid in ("TALB", "TAL"):
            fields.setdefault("album", _decode_text(data))
        elif fid in ("TPE2", "TP2"):
            fields.setdefault("album_artist", _decode_text(data))
        elif fid in ("TRCK", "TRK"):
            fields.setdefault("track", _decode_text(data))
        elif fid in ("USLT", "ULT") and len(data) > 4:
            enc = data[0]
            _, text = _split_terminated(data[4:], enc)     # skip the description
            try:
                txt = text.decode({0: "latin-1", 1: "utf-16", 2: "utf-16-be"}.get(enc, "utf-8"), errors="replace")
            except Exception:
                txt = text.decode("latin-1", errors="replace")
            if txt.strip():
                fields.setdefault("lyrics", txt)
        elif fid in ("APIC", "PIC"):
            p = parse_apic(data, v22)
            if p is not None:
                if v22:
                    pictures.append((3, p))
                else:
                    pictures.append(p)
    pic = None
    if pictures:
        front = [p for p in pictures if p[0] == 3]
        pic = (front or pictures)[0][1]
    return total, fields, pic


def parse_id3v1(buf):
    if len(buf) < 128 or buf[-128:-125] != b"TAG":
        return {}
    t = buf[-128:]

    def s(b):
        return b.split(b"\x00")[0].decode("latin-1", "replace").strip()
    f = {"title": s(t[3:33]), "artist": s(t[33:63]), "album": s(t[63:93])}
    if t[125] == 0 and t[126]:
        f["track"] = str(t[126])
    return {k: v for k, v in f.items() if v}


# --------------------------------------------------------------------------
# MPEG frame walk

_BR = {
    (1, 3): [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320],
    (2, 3): [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160],
}
_SR = {1: [44100, 48000, 32000], 2: [22050, 24000, 16000], 25: [11025, 12000, 8000]}


def _hdr(b, i):
    if b[i] != 0xFF or (b[i + 1] & 0xE0) != 0xE0:
        return None
    ver_bits = (b[i + 1] >> 3) & 3
    layer = (b[i + 1] >> 1) & 3
    if ver_bits == 1 or layer != 1:       # reserved version / not layer III
        return None
    ver = {3: 1, 2: 2, 0: 25}[ver_bits]
    bri = (b[i + 2] >> 4) & 15
    sri = (b[i + 2] >> 2) & 3
    if bri == 0 or bri == 15 or sri == 3:
        return None
    pad = (b[i + 2] >> 1) & 1
    ch = 1 if ((b[i + 3] >> 6) & 3) == 3 else 2
    br = _BR[(1 if ver == 1 else 2, 3)][bri] * 1000
    sr = _SR[ver][sri]
    if ver == 1:
        flen = 144 * br // sr + pad
        spf = 1152
    else:
        flen = 72 * br // sr + pad
        spf = 576
    return flen, spf, sr, ch


def mpeg_info(buf, start):
    """Walk frames: returns (samples, sample_rate, channels, frames)."""
    n = len(buf)
    end = n
    if n >= 128 and buf[-128:-125] == b"TAG":
        end -= 128
    i = start
    frames = 0
    samples = 0
    sr = ch = 0
    while i + 4 <= end:
        h = _hdr(buf, i)
        if h is None:
            i += 1
            continue
        flen, spf, fsr, fch = h
        if frames == 0:
            # require a second valid frame right after the first to avoid
            # syncing on garbage
            j = i + flen
            if j + 4 <= end:
                h2 = _hdr(buf, j)
                if h2 is None or h2[2] != fsr:
                    i += 1
                    continue
            sr, ch = fsr, fch
        elif fsr != sr:
            i += 1
            continue
        frames += 1
        samples += spf
        i += flen
    return samples, sr, ch, frames


# --------------------------------------------------------------------------
# artwork

def to_rgb565(img):
    img = img.convert("RGB")
    out = bytearray(img.width * img.height * 2)
    k = 0
    for r, g, b in img.getdata():
        v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out[k] = v & 0xFF
        out[k + 1] = v >> 8
        k += 2
    return bytes(out)


def cover_square(img, size):
    w, h = img.size
    s = min(w, h)
    img = img.crop(((w - s) // 2, (h - s) // 2, (w - s) // 2 + s, (h - s) // 2 + s))
    return img.resize((size, size), Image.LANCZOS)


# --------------------------------------------------------------------------
# drive detection / sources

def find_ipod_root():
    if os.name != "nt":
        return None
    for letter in string.ascii_uppercase[3:]:
        root = Path(f"{letter}:\\")
        try:
            if (root / "iPod_Control").is_dir():
                return root
        except OSError:
            continue
    return None


def default_sources():
    home = Path(os.environ.get("USERPROFILE") or Path.home())
    music = home / "Music"
    return [music / "music", music]          # music\\ recursive, Music\\ top level only


def collect(sources, want_flac):
    seen = {}
    for idx, src in enumerate(sources):
        src = Path(src)
        if src.is_file():
            cands = [src]
        elif src.is_dir():
            # The first default source is scanned recursively; a bare Music
            # folder only contributes its loose files (it also holds games,
            # videos and an iTunes folder).
            recursive = not (idx > 0 and src == default_sources()[1])
            it = src.rglob("*") if recursive else src.glob("*")
            cands = [p for p in it if p.is_file()]
        else:
            print(f"  ! source not found: {src}")
            continue
        for p in sorted(cands):
            ext = p.suffix.lower()
            if ext == ".mp3" or (want_flac and ext == ".flac"):
                if "itunes" in [part.lower() for part in p.parts[:-1]][-2:]:
                    continue
                key = p.stem.casefold()
                if ext == ".flac" and key in seen:
                    continue                 # an MP3 of the same name wins
                seen[key] = p
    return list(seen.values())


def transcode_flac(src, cache_dir):
    cache_dir.mkdir(parents=True, exist_ok=True)
    dst = cache_dir / (src.stem + ".mp3")
    if dst.exists() and dst.stat().st_mtime >= src.stat().st_mtime and dst.stat().st_size > 0:
        return dst
    tmp = dst.with_suffix(".tmp.mp3")
    cmd = ["ffmpeg", "-v", "error", "-y", "-i", str(src), "-map", "0:a:0", "-map", "0:v?",
           "-c:v", "copy", "-c:a", "libmp3lame", "-q:a", "2", "-id3v2_version", "3",
           "-disposition:v", "attached_pic", str(tmp)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        # retry without the picture stream (some covers are not mappable)
        cmd = ["ffmpeg", "-v", "error", "-y", "-i", str(src), "-map", "0:a:0",
               "-c:a", "libmp3lame", "-q:a", "2", "-id3v2_version", "3", str(tmp)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"  ! ffmpeg failed for {src.name}: {r.stderr.strip()[:200]}")
            return None
    os.replace(tmp, dst)
    return dst


def write_atomic(path, data, dry):
    if dry:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


# --------------------------------------------------------------------------

LRC_LINE = re.compile(r"^\[(\d+):(\d+(?:\.\d+)?)\](.*)$")


def lyrics_for_device(text):
    """Fold to the device's ASCII font; keep [mm:ss.xx] stamps; drop LRC tags."""
    out = []
    for raw in text.replace("\r\n", "\n").replace("\r", "\n").split("\n"):
        line = raw.strip()
        m = LRC_LINE.match(line)
        if m:
            words = fold_ascii(m.group(3)).strip()
            out.append(f"[{int(m.group(1)):02d}:{float(m.group(2)):05.2f}]{words}")
        elif re.match(r"^\[[a-z]+:.*\]$", line):      # [ar:...] [ti:...] metadata
            continue
        else:
            out.append(fold_ascii(line))
    while out and not out[-1]:
        out.pop()
    return "\n".join(out[:400]) + "\n" if any(out) else ""


def fetch_lyrics(cache_dir, artist, title, album, dur_ms):
    """lrclib.net: synced lyrics when available, else plain. Cached per track."""
    key = hashlib.sha1(f"{artist}|{title}|{album}|{dur_ms // 1000}".encode()).hexdigest()
    cp = cache_dir / f"{key}.json"
    if cp.exists():
        try:
            d = json.loads(cp.read_text(encoding="utf-8"))
        except Exception:
            d = {}
    else:
        q = urllib.parse.urlencode({"artist_name": artist, "track_name": title,
                                    "album_name": album, "duration": dur_ms // 1000})
        req = urllib.request.Request(f"https://lrclib.net/api/get?{q}",
                                     headers={"User-Agent": "DarwinMusicSync/1.0 (iPod nano homebrew)"})
        try:
            with urllib.request.urlopen(req, timeout=12) as r:
                d = json.loads(r.read().decode("utf-8"))
        except Exception:
            d = {}
        cache_dir.mkdir(parents=True, exist_ok=True)
        cp.write_text(json.dumps(d), encoding="utf-8")
    return d.get("syncedLyrics") or d.get("plainLyrics") or ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--src", action="append", help="source folder or file (repeatable)")
    ap.add_argument("--dest", help="iPod root (default: auto-detect a drive with iPod_Control)")
    ap.add_argument("--out-local", help="build into this local folder instead of the iPod")
    ap.add_argument("--no-flac", action="store_true", help="skip .flac files")
    ap.add_argument("--no-art", action="store_true", help="do not extract artwork")
    ap.add_argument("--fetch-lyrics", action="store_true",
                    help="look up lyrics missing from the tags on lrclib.net (cached)")
    ap.add_argument("--prune", action="store_true", help="delete \\Music\\*.mp3 not in the sources")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    if args.out_local:
        root = Path(args.out_local)
        root.mkdir(parents=True, exist_ok=True)
    elif args.dest:
        root = Path(args.dest)
    else:
        root = find_ipod_root()
        if root is None:
            sys.exit("No iPod found (no drive with \\iPod_Control). Use --dest X:\\")
    if not args.out_local and not (root / "iPod_Control").is_dir():
        sys.exit(f"{root} does not look like an iPod (no iPod_Control folder)")

    music_dir = root / "Music"
    art_dir = music_dir / "Artwork"
    sources = [Path(s) for s in args.src] if args.src else default_sources()
    want_flac = not args.no_flac and shutil.which("ffmpeg") is not None
    if not args.no_flac and not want_flac:
        print("note: ffmpeg not on PATH, .flac files are skipped")
    if not HAVE_PIL and not args.no_art:
        print("note: Pillow not installed, artwork is skipped (pip install pillow)")

    files = collect(sources, want_flac)
    print(f"Sources: {', '.join(str(s) for s in sources)}")
    print(f"Found {len(files)} track(s); target {music_dir}")

    cache = Path(os.environ.get("LOCALAPPDATA") or tempfile.gettempdir()) / "DarwinMusicSync" / "flac2mp3"
    lyr_cache = cache.parent / "lyrics"
    if not args.dry_run:
        music_dir.mkdir(parents=True, exist_ok=True)

    tracks = []
    copied = skipped = failed = 0
    copied_bytes = 0
    art_ids = {}
    art_blobs = []           # (art_id, full565, thumb565)
    names_on_device = set()

    for src in files:
        local = src
        if src.suffix.lower() == ".flac":
            if args.dry_run:
                print(f"  would transcode {src.name}")
                continue
            local = transcode_flac(src, cache)
            if local is None:
                failed += 1
                continue
        name = local.name
        dst = music_dir / name
        names_on_device.add(name.casefold())
        size = local.stat().st_size
        try:
            same = dst.exists() and dst.stat().st_size == size
        except OSError:
            same = False
        if same:
            skipped += 1
        elif args.dry_run:
            print(f"  would copy {name} ({size / 1048576:.1f} MB)")
            copied += 1
            copied_bytes += size
        else:
            tmp = dst.with_name(dst.name + ".part")
            shutil.copyfile(local, tmp)
            os.replace(tmp, dst)
            copied += 1
            copied_bytes += size
            print(f"  copied {name} ({size / 1048576:.1f} MB)")

        data = local.read_bytes()
        tag_len, fields, pic = parse_id3v2(data)
        v1 = parse_id3v1(data)
        for k, v in v1.items():
            fields.setdefault(k, v)
        samples, sr, ch, nframes = mpeg_info(data, tag_len)
        if nframes == 0 or sr == 0:
            print(f"  ! {name}: no MPEG layer III frames, skipped from index")
            failed += 1
            continue
        dur_ms = samples * 1000 // sr

        art = -1
        if pic and HAVE_PIL and not args.no_art:
            h = hashlib.sha1(pic).hexdigest()
            if h in art_ids:
                art = art_ids[h]
            else:
                try:
                    im = Image.open(io.BytesIO(pic))
                    im.load()
                    full = to_rgb565(cover_square(im, ART_SIZE))
                    thumb = to_rgb565(cover_square(im, THUMB_SIZE))
                    art = len(art_blobs)
                    art_ids[h] = art
                    art_blobs.append((art, full, thumb))
                except Exception as e:
                    print(f"  ! {name}: artwork not decodable ({e})")

        trk = 0
        t = fields.get("track", "")
        try:
            trk = int(t.split("/")[0]) if t else 0
        except ValueError:
            trk = 0
        title = clean_field(fields.get("title"), fold_ascii(local.stem) or "Untitled")
        artist = clean_field(fields.get("artist"), "Unknown Artist")
        album = clean_field(fields.get("album"), "Unknown Album")
        aartist = clean_field(fields.get("album_artist"), artist)
        lyr = fields.get("lyrics", "")
        if not lyr and args.fetch_lyrics and not args.dry_run:
            lyr = fetch_lyrics(lyr_cache, fields.get("artist") or artist, fields.get("title") or title,
                               fields.get("album") or album, dur_ms)
        tracks.append((name, title, artist, album, aartist, trk, dur_ms, sr, ch, art, lyr))

    tracks.sort(key=lambda t: (t[1].casefold(), t[2].casefold()))

    lines = [f"{INDEX_MAGIC}\t{INDEX_VERSION}\t{len(tracks)}"]
    for (name, title, artist, album, aartist, trk, dur_ms, sr, ch, art, _lyr) in tracks:
        f = [name.replace("\t", " ").replace("\n", " ")] + [title, artist, album, aartist]
        lines.append("T\t" + "\t".join(f) + f"\t{trk}\t{dur_ms}\t{sr}\t{ch}\t{art}")
    index = ("\n".join(lines) + "\n").encode("utf-8")

    if art_blobs and not args.dry_run:
        art_dir.mkdir(parents=True, exist_ok=True)
        for art, full, _ in art_blobs:
            p = art_dir / f"{art}.565"
            if not (p.exists() and p.read_bytes() == full):
                write_atomic(p, full, False)
        thumbs = bytearray(b"THM1" + struct.pack("<IHH", len(art_blobs), THUMB_SIZE, THUMB_SIZE))
        for _, _, th in art_blobs:
            thumbs += th
        write_atomic(art_dir / "thumbs.bin", bytes(thumbs), False)
        # stale covers from an earlier run with more artwork
        for p in art_dir.glob("*.565"):
            try:
                if int(p.stem) >= len(art_blobs):
                    p.unlink()
            except ValueError:
                pass
    write_atomic(music_dir / "library.idx", index, args.dry_run)

    # lyrics by index position (the order of library.idx)
    lyr_dir = music_dir / "Lyrics"
    nlyr = 0
    if not args.dry_run:
        wanted = set()
        for n, t in enumerate(tracks):
            text = lyrics_for_device(t[10]) if t[10] else ""
            if not text:
                continue
            lyr_dir.mkdir(parents=True, exist_ok=True)
            p = lyr_dir / f"{n}.lrc"
            data = text.encode("ascii", "replace")
            if not (p.exists() and p.read_bytes() == data):
                write_atomic(p, data, False)
            wanted.add(p.name)
            nlyr += 1
        if lyr_dir.is_dir():
            for p in lyr_dir.glob("*.lrc"):
                if p.name not in wanted:
                    p.unlink()

    pruned = 0
    if args.prune and music_dir.is_dir():
        for p in music_dir.glob("*.mp3"):
            if p.name.casefold() not in names_on_device:
                print(f"  prune {p.name}")
                if not args.dry_run:
                    p.unlink()
                pruned += 1

    total = sum((music_dir / t[0]).stat().st_size for t in tracks if (music_dir / t[0]).exists())
    print()
    print(f"Copied {copied} file(s) ({copied_bytes / 1048576:.1f} MB), skipped {skipped} already present,"
          f" {failed} failed, {pruned} pruned.")
    print(f"Indexed {len(tracks)} track(s), {len(art_blobs)} artwork image(s), {nlyr} with lyrics; "
          f"{total / 1048576:.1f} MB of music in {music_dir}")
    print(f"Index: {music_dir / 'library.idx'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
