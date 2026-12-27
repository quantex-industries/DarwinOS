# Darwin

![Darwin on iPod nano](docs/promo/hero.png)

A modern Home Screen, Control Center, a Liquid Glass music player and phone tethering for the iPod nano (7th generation).

![Darwin features](docs/promo/gallery.png)

![Cover Flow](docs/promo/coverflow.png)

## What's new

![Home Screen — app folders and Apple Music in the dock](docs/media/slides/01-hero.png)

![Games Center and Tools Center app folders](docs/media/slides/02-folders.png)

![Apple TV — trailers, artwork and your downloaded library](docs/media/slides/03-appletv.png)

![App Store — install apps over Bluetooth tethering](docs/media/slides/04-appstore.png)

![Built-in games — Temple Dash, Fort Fling, Snip It](docs/media/slides/05-games.png)

![Cover Flow — turn the iPod sideways](docs/media/slides/06-coverflow.png)

![Icon craft](docs/media/slides/07-icons.png)

![Darwin in every iPod nano color](docs/media/slides/08-lineup.png)

## Install

1. Plug in the iPod nano.
2. Download **Darwin-Installer.exe** from [Releases](../../releases) and run it (64-bit Windows 10/11).
3. When it says Done, restart the iPod: hold Sleep/Wake + Home.

If the iPod doesn't have NanoApps yet, the installer sets it up first and walks you through one Shift-click in iTunes or Apple Devices. Your music and files stay on the iPod.

## Channels

| Channel | What it is |
|---|---|
| **Darwin** | Stable releases (`v3.5`, …). Use this one. |
| **Cosmo** | Nightly test builds from the `cosmo` branch. Newest features, may break. |

## Build

```powershell
# installer (needs the payload in dist\payload; see scripts\sync-apps-from-ipod.py)
powershell -File scripts\windows-installer\build-exe.ps1 -Channel Cosmo
# publish a channel
powershell -File scripts\publish.ps1 -Channel Cosmo
powershell -File scripts\publish.ps1 -Channel Darwin -Version 3.6
# tests
python -m unittest discover -s tests
```

Sources: `launcher/source/apps` (Darwin, iTunes, Safari) and `launcher/source/nanoapps-overlay` (resident, netd and SDK changes, laid out like [NanoApps](https://github.com/nfzerox/NanoApps)).

## License

See `LICENSE` and `THIRD-PARTY-NOTICES.md`. NanoNET (phone tethering) is Apache-2.0 and uses btstack, which is free for non-commercial use only.

Darwin is an independent project, not affiliated with or endorsed by Apple Inc.
