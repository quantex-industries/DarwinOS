# Darwin — marketing slides

Apple-style product slides highlighting what Darwin adds to the iPod nano 7G.
1600×1000 PNGs. Regenerate any time with:

```
python tools/make_slides.py
```

The screens are pixel-faithful recreations of the shipped UI (exact colors,
FontAwesome glyphs and layouts from the app code), composited into iPod nano 7G
frames. Swap in real device captures later if desired — same frames, same crops.

| Slide | Highlights |
|-------|-----------|
| `01-hero.png` | Home screen — folders, dock with Apple Music, full app grid |
| `02-folders.png` | Games Center + Tools Center app folders |
| `03-appletv.png` | Apple TV — scraped art/metadata, shelves, Library |
| `04-appstore.png` | App Store — offline Today page, GET installs over BT/GitHub |
| `05-games.png` | Temple Dash, Fort Fling, Snip It |
| `06-coverflow.png` | Cover Flow (turn the iPod sideways) |
| `07-icons.png` | Icon craft — Duskbanner, Music, TV, App Store, games |
| `08-lineup.png` | The lineup, every color |

## Paste into the main README

```markdown
![Darwin](docs/media/slides/01-hero.png)
![App folders](docs/media/slides/02-folders.png)
![Apple TV](docs/media/slides/03-appletv.png)
![App Store](docs/media/slides/04-appstore.png)
![Games](docs/media/slides/05-games.png)
![Cover Flow](docs/media/slides/06-coverflow.png)
![Icons](docs/media/slides/07-icons.png)
![Lineup](docs/media/slides/08-lineup.png)
```
