"""Copy the apps on a connected iPod, byte for byte, into the installer payload.

    py -3.12 scripts/sync-apps-from-ipod.py [E:]

Every /Apps/*.nanoapp folder is copied to dist/payload/apps (replacing the
folder of the same name) and checked by SHA-256 against the iPod. The iPod
itself is only read. Rebuild the installer afterwards with
scripts/windows-installer/build-exe.ps1.
"""
import hashlib
import shutil
import string
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PAYLOAD_APPS = ROOT / "dist" / "payload" / "apps"


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def find_ipod(arg=None) -> Path:
    if arg:
        return Path(arg.rstrip("\\/") + "\\")
    for letter in string.ascii_uppercase:
        root = Path(f"{letter}:\\")
        try:
            if (root / "iPod_Control").is_dir() and (root / "Apps").is_dir():
                return root
        except OSError:
            pass
    sys.exit("No iPod with NanoApps found. Connect it in disk mode.")


def main() -> None:
    ipod = find_ipod(sys.argv[1] if len(sys.argv) > 1 else None)
    apps = sorted(p for p in (ipod / "Apps").iterdir() if p.is_dir() and p.suffix == ".nanoapp")
    PAYLOAD_APPS.mkdir(parents=True, exist_ok=True)
    changed = 0
    for app in apps:
        dst = PAYLOAD_APPS / app.name
        before = {f.name: sha(f) for f in dst.iterdir()} if dst.is_dir() else None
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(app, dst)
        for f in app.rglob("*"):
            if f.is_file() and sha(f) != sha(dst / f.relative_to(app)):
                sys.exit(f"copy check failed: {f}")
        after = {f.name: sha(f) for f in dst.iterdir()}
        state = "new" if before is None else ("updated" if before != after else "same")
        changed += state != "same"
        print(f"  {state:8} {app.name}")
    print(f"{len(apps)} apps copied from {ipod} ({changed} new or updated) -> {PAYLOAD_APPS}")


if __name__ == "__main__":
    main()
