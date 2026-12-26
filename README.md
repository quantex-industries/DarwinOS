# Darwin

![Darwin on iPod nano](docs/promo/hero.png)

A modern Home Screen, Control Center, a Liquid Glass music player and phone tethering for the iPod nano (7th generation).

![Darwin features](docs/promo/gallery.png)

![Cover Flow](docs/promo/coverflow.png)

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
