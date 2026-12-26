"""
Darwin Installer - one-click Windows updater for an iPod nano 7th generation
that already runs NanoApps (firmware 1.1.2 with the NanoApps resident).

It finds the iPod by its drive (any letter: a volume with iPod_Control and Apps),
backs up everything it is about to replace, then installs:

  Apps/      Darwin (home screen), iTunes, Safari, NanoNET (BT PAN, Net Demo) and
             the full NanoApps app set, exactly as on the reference iPod
  Library/   resident.hbapp, netd.hbapp, NanoNet/nanonet.hbapp
  Data/Home/Wallpapers/   Darwin wallpapers and lock-screen depth masks
  Apps/.homeboot          start in Darwin (only if not set already)

App folders go through NanoApps' own installer (tools/app_install.py, bundled),
which keeps the iPod's app catalog consistent and rolls back on a failed write.
Every file is read back and compared after copying. An iPod that is not yet
running NanoApps gets it first through Apple's updater (nanoapps_setup.py): the
installer downloads the pinned NanoApps IPSW and guides the one Shift-click.

Build: scripts/windows-installer/build-exe.ps1 (PyInstaller, one file).
"""
from __future__ import annotations

import ctypes
import hashlib
import os
import shutil
import string
import subprocess
import sys
import tempfile
import time
from pathlib import Path

try:  # written by build-exe.ps1: which channel and build this .exe is
    from build_info import BUILD, CHANNEL, VERSION
except ImportError:
    CHANNEL, VERSION, BUILD = "Darwin", "3.5", "source"
APP_NAME = "Darwin Installer"


def resource_root() -> Path:
    base = getattr(sys, "_MEIPASS", None)
    return Path(base) if base else Path(__file__).resolve().parent


ROOT = resource_root()
PAYLOAD = ROOT / "payload"
TOOLS = ROOT / "tools"
if not TOOLS.is_dir():  # running from source: use the NanoApps checkout next to Darwin
    TOOLS = ROOT.parents[3] / "NanoApps" / "tools"
sys.path.insert(0, str(TOOLS))
import app_install  # noqa: E402  (NanoApps tools/app_install.py)
sys.path.insert(0, str(ROOT))
import nanoapps_setup  # noqa: E402


def say(msg: str = "") -> None:
    print(msg, flush=True)


def sha(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def drive_label(root: str) -> str:
    buf = ctypes.create_unicode_buffer(261)
    try:
        ctypes.windll.kernel32.GetVolumeInformationW(root, buf, 261, None, None, None, None, 0)
    except Exception:
        return ""
    return buf.value


def find_ipods() -> list[Path]:
    found = []
    for letter in string.ascii_uppercase:
        root = Path(f"{letter}:\\")
        try:
            if (root / "iPod_Control").is_dir():
                found.append(root)
        except OSError:
            continue
    return found


def choose_ipod() -> Path:
    while True:
        ipods = find_ipods()
        if len(ipods) == 1:
            return ipods[0]
        if len(ipods) > 1:
            say("More than one iPod is connected:")
            for i, r in enumerate(ipods, 1):
                say(f"  {i}. {r}  {drive_label(str(r))}")
            pick = input("Number of the iPod to update: ").strip()
            if pick.isdigit() and 1 <= int(pick) <= len(ipods):
                return ipods[int(pick) - 1]
            continue
        say("No iPod found. Connect the iPod nano with its USB cable and wait for its")
        say("drive to appear in File Explorer (it must be in disk mode).")
        if input("Press Enter to look again, or type Q to quit: ").strip().lower() == "q":
            sys.exit(1)


def copy_verified(src: Path, dst: Path, backup: Path, root: Path, log: list) -> bool:
    """Copy src over dst (backing dst up first). Returns True if it changed."""
    if dst.exists() and dst.stat().st_size == src.stat().st_size and sha(dst) == sha(src):
        return False
    if dst.exists():
        b = backup / dst.relative_to(root)
        b.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(dst, b)
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_name(dst.name + ".darwin-tmp")
    shutil.copyfile(src, tmp)
    os.replace(tmp, dst)
    if sha(dst) != sha(src):
        raise IOError(f"verification failed: {dst}")
    log.append(str(dst.relative_to(root)))
    return True


def eject(root: Path) -> bool:
    letter = str(root)[:2] + "\\"
    ps = (f"$s=New-Object -ComObject Shell.Application; $d=$s.Namespace(17).ParseName('{letter}');"
          f" if($d){{$d.InvokeVerb('Eject')}}; Start-Sleep -Seconds 4")  # the verb runs async
    for _ in range(3):
        subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, timeout=60)
        time.sleep(4)
        if not (root / "iPod_Control").exists():
            return True
    return False


def main() -> int:
    os.system("")  # enable ANSI on Windows 10 consoles
    label = VERSION if CHANNEL == "Darwin" else f"Cosmo (nightly) {BUILD}"
    say(f"=== {APP_NAME} {label} ===")
    say("Updates Darwin (iOS-style home screen), iTunes, Safari, NanoNET phone tethering,")
    say("the NanoApps apps and the resident on an iPod nano 7th generation.")
    say()
    if not PAYLOAD.is_dir():
        say("The installer is damaged: its payload is missing.")
        return 2
    ipod = choose_ipod()
    say(f"iPod found: {ipod}  {drive_label(str(ipod))}")
    stub = (PAYLOAD / "firmware" / "scsi-stub.bin").read_bytes()
    if not nanoapps_setup.nanoapps_active(ipod, stub):
        near = Path(sys.executable).parent if getattr(sys, "frozen", False) else ROOT
        ipod = nanoapps_setup.setup(ipod, stub, say, input, near, find_ipods)
    (ipod / "Apps").mkdir(exist_ok=True)

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = Path(os.environ.get("USERPROFILE", tempfile.gettempdir())) / "Documents" / "Darwin-Backups" / stamp
    backup.mkdir(parents=True, exist_ok=True)
    say(f"Backups of replaced files: {backup}")
    say()
    changed: list[str] = []

    # 1. apps, through the NanoApps installer (catalog-aware, rolls back on failure)
    say("Installing apps...")
    with tempfile.TemporaryDirectory() as td:
        staged = Path(td)
        for app in sorted((PAYLOAD / "apps").iterdir()):
            if app.is_dir():
                shutil.copytree(app, staged / app.name)
        say(f"  {sum(1 for a in staged.iterdir())} apps")
        app_install.install(staged, ipod, backup / "apps",
                            resident=str(PAYLOAD / "library" / "resident.hbapp"))
    changed.append("Library/resident.hbapp (with the apps)")
    for app in (PAYLOAD / "apps").iterdir():
        for f in app.iterdir():
            if sha(f) != sha(ipod / "Apps" / app.name / f.name):
                raise IOError(f"app verification failed: {app.name}/{f.name}")

    # 2. system files
    say("Installing system files...")
    for src in (PAYLOAD / "library").rglob("*"):
        if src.is_file():
            copy_verified(src, ipod / "Library" / src.relative_to(PAYLOAD / "library"), backup, ipod, changed)

    # 3. wallpapers
    say("Installing wallpapers...")
    n = 0
    for src in sorted((PAYLOAD / "wallpapers").iterdir()):
        if copy_verified(src, ipod / "Data" / "Home" / "Wallpapers" / src.name, backup, ipod, changed):
            n += 1
    say(f"  {n} updated")

    # 4. NanoApps sample data (books, notes, decks): only files the iPod lacks
    added = 0
    for src in (PAYLOAD / "data").rglob("*"):
        dst = ipod / "Data" / src.relative_to(PAYLOAD / "data")
        if src.is_file() and not dst.exists():
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, dst)
            added += 1
    if added:
        say(f"Added {added} NanoApps sample files.")

    # 5. start in Darwin (keep the user's choice if they turned it off before)
    hb = ipod / "Apps" / ".homeboot"
    if not hb.exists():
        hb.write_text("hb.home", encoding="ascii")
        changed.append("Apps/.homeboot")
        say("Darwin set as the home screen (Settings > Home Screen > Default Launcher).")

    (ipod / "Library" / "DarwinVersion.txt").write_text(f"Darwin {VERSION} ({CHANNEL} {BUILD}) installed {stamp}\n", encoding="ascii")
    say()
    say(f"Done: {len(changed)} files updated.")
    say("Ejecting the iPod...")
    if eject(ipod):
        say("Ejected. Now restart the iPod: hold Sleep/Wake + Home until the Apple logo.")
    else:
        say("Could not eject automatically: eject it in File Explorer, then restart it")
        say("(hold Sleep/Wake + Home until the Apple logo).")
    say()
    say("Phone internet: Settings > Bluetooth > Pair a Phone. Turn on Bluetooth tethering")
    say("on the phone first. NanoNET (BT PAN) is Apache-2.0 with btstack: non-commercial use.")
    input("Press Enter to close.")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception as e:  # keep the window open so the message can be read
        say()
        say(f"ERROR: {e}")
        say("Nothing was left half-written: the app installer rolls back on failure, and")
        say("replaced files are in Documents\\Darwin-Backups.")
        input("Press Enter to close.")
        sys.exit(1)
