"""First-time NanoApps firmware setup for the Darwin installer (Windows).

The firmware itself is installed by Apple's own updater: iTunes or Apple Devices,
Shift-click "Check for Update", pick the NanoApps IPSW. That is the method the
NanoApps project documents, and the iPod's music and files are kept. This module
does everything around that click:

  * tells whether NanoApps is already running, over USB: NanoApps answers the
    SCSI command c6 98 02 <address> with its own debug channel; stock firmware
    does not. The 140 bytes at 0x0819c1d4 must match NanoApps' scsi-stub
    (the same check NanoApps' ./start makes after an update);
  * reads the iPod's UpdaterFamilyID (37 = 2012 model, 39 = 2015 model) from
    its SysInfoExtended (SCSI INQUIRY vital product pages) to pick the IPSW;
  * downloads that IPSW from the pinned NanoApps GitHub release and checks its
    SHA-256 (or uses a copy in a Firmware folder next to the installer);
  * opens iTunes or Apple Devices, puts the IPSW path on the clipboard and
    waits until the iPod comes back running NanoApps.
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as W
import hashlib
import os
import re
import struct
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

# NanoApps release this Darwin build was checked against (same firmware sources
# and runtime ABI as the resident shipped in the payload).
RELEASE = "build-31946cd88c9f54d0fd9f0f5517c1e78a2f99138e"
BASE_URL = f"https://github.com/nfzerox/NanoApps/releases/download/{RELEASE}/"
IPSW = {
    "2012": ("NanoApps-2012-Model.ipsw", 193264616,
             "6949351d44cba4d163810de243fa3fcf30e717970f1e034361eb1b609a68b346"),
    "2015": ("NanoApps-2015-Model.ipsw", 193264631,
             "fd1e491ce0c1c38141dde5d9c072c6a59211996e16b3f98bbaabb0e5327b899c"),
}
FAMILY = {37: "2012", 39: "2015"}
STUB_ADDR = 0x0819C1D4

# ---- SCSI pass-through ---------------------------------------------------------
_k = ctypes.WinDLL("kernel32", use_last_error=True)
_k.CreateFileW.restype = W.HANDLE
IOCTL_SCSI_PASS_THROUGH_DIRECT = 0x4D014
INVALID = W.HANDLE(-1).value


class _SPTD(ctypes.Structure):
    _fields_ = [("Length", W.USHORT), ("ScsiStatus", ctypes.c_ubyte), ("PathId", ctypes.c_ubyte),
                ("TargetId", ctypes.c_ubyte), ("Lun", ctypes.c_ubyte), ("CdbLength", ctypes.c_ubyte),
                ("SenseInfoLength", ctypes.c_ubyte), ("DataIn", ctypes.c_ubyte),
                ("DataTransferLength", W.ULONG), ("TimeOutValue", W.ULONG),
                ("DataBuffer", ctypes.c_void_p), ("SenseInfoOffset", W.ULONG),
                ("Cdb", ctypes.c_ubyte * 16)]


class _SPTDS(ctypes.Structure):
    _fields_ = [("s", _SPTD), ("pad", W.ULONG), ("sense", ctypes.c_ubyte * 32)]


def _scsi_in(drive: Path, cdb: bytes, n: int) -> bytes | None:
    """Run one data-in SCSI command on the iPod's volume; None if it failed."""
    path = "\\\\.\\" + str(drive)[:2]
    h = _k.CreateFileW(path, 0xC0000000, 3, None, 3, 0, None)
    if h in (None, INVALID):
        return None
    try:
        buf = ctypes.create_string_buffer(n)
        x = _SPTDS()
        x.s.Length = ctypes.sizeof(_SPTD)
        x.s.CdbLength = len(cdb)
        x.s.SenseInfoLength = 32
        x.s.DataIn = 1
        x.s.DataTransferLength = n
        x.s.TimeOutValue = 5
        x.s.DataBuffer = ctypes.cast(buf, ctypes.c_void_p)
        x.s.SenseInfoOffset = _SPTDS.sense.offset
        for i, b in enumerate(cdb):
            x.s.Cdb[i] = b
        ret = W.DWORD()
        ok = _k.DeviceIoControl(h, IOCTL_SCSI_PASS_THROUGH_DIRECT, ctypes.byref(x), ctypes.sizeof(x),
                                ctypes.byref(x), ctypes.sizeof(x), ctypes.byref(ret), None)
        if not ok or x.s.ScsiStatus != 0:
            return None
        return buf.raw[:x.s.DataTransferLength]
    finally:
        _k.CloseHandle(h)


def nanoapps_active(drive: Path, stub: bytes) -> bool:
    data = _scsi_in(drive, bytes([0xC6, 0x98, 0x02]) + struct.pack(">I", STUB_ADDR), 512)
    return bool(data) and data[:len(stub)] == stub


def _vpd(drive: Path, page: int) -> bytes:
    data = _scsi_in(drive, bytes([0x12, 0x01, page, 0x00, 0xFF, 0x00]), 255)
    if not data or len(data) < 4:
        return b""
    return data[4:4 + data[3]]


def model_revision(drive: Path) -> str | None:
    """'2012' or '2015' from the iPod's own SysInfoExtended, else None."""
    pages = _vpd(drive, 0xC0)
    xml = b"".join(_vpd(drive, p) for p in pages)
    m = re.search(rb"<key>UpdaterFamilyID</key>\s*<integer>(\d+)</integer>", xml)
    if m:
        return FAMILY.get(int(m.group(1)))
    return None


# ---- IPSW ----------------------------------------------------------------------
def _sha(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def get_ipsw(revision: str, say, near: Path) -> Path:
    name, size, digest = IPSW[revision]
    for cand in (near / "Firmware" / name, near / name):
        if cand.is_file() and cand.stat().st_size == size and _sha(cand) == digest:
            say(f"Using {cand}")
            return cand
    cache = Path(os.environ.get("LOCALAPPDATA", near)) / "DarwinInstaller"
    cache.mkdir(parents=True, exist_ok=True)
    dst = cache / name
    if dst.is_file() and dst.stat().st_size == size and _sha(dst) == digest:
        return dst
    say(f"Downloading {name} from the NanoApps project (193 MB)...")
    tmp = dst.with_suffix(".part")
    req = urllib.request.Request(BASE_URL + name, headers={"User-Agent": "Darwin-Installer"})
    with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as f:
        got, last = 0, -1
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
            got += len(chunk)
            pct = got * 100 // size
            if pct != last and pct % 5 == 0:
                print(f"\r  {pct:3d}%", end="", flush=True)
                last = pct
    print()
    if tmp.stat().st_size != size or _sha(tmp) != digest:
        tmp.unlink(missing_ok=True)
        raise IOError("the downloaded IPSW failed its SHA-256 check; try again")
    os.replace(tmp, dst)
    return dst


# ---- Apple's updater -------------------------------------------------------------
def _ps(cmd: str) -> str:
    r = subprocess.run(["powershell", "-NoProfile", "-Command", cmd], capture_output=True, text=True, timeout=60)
    return r.stdout.strip()


def open_updater(ipsw: Path) -> str:
    """Open iTunes or Apple Devices; returns the app's name ('' if neither)."""
    _ps(f"Set-Clipboard -Value '{ipsw}'")
    subprocess.run(["explorer", "/select,", str(ipsw)])
    for exe in (Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "iTunes" / "iTunes.exe",
                Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "iTunes" / "iTunes.exe"):
        if exe.is_file():
            subprocess.Popen([str(exe)])
            return "iTunes"
    for pkg, app, label in (("AppleInc.AppleDevices", "App", "Apple Devices"),
                            ("AppleInc.iTunes", "iTunes", "iTunes")):
        fam = _ps(f"(Get-AppxPackage {pkg}).PackageFamilyName")
        if fam:
            subprocess.run(["explorer", f"shell:AppsFolder\\{fam}!{app}"])
            return label
    return ""


def setup(drive: Path, stub: bytes, say, ask, near: Path, find_ipods) -> Path:
    """Guide the NanoApps firmware update; returns the iPod's drive afterwards."""
    say()
    say("This iPod is not running NanoApps yet. Darwin needs it, so it goes on first.")
    say("Apple's own updater installs it: your music, photos and files stay on the iPod.")
    rev = model_revision(drive)
    if rev:
        say(f"Model: iPod nano 7th generation ({rev}).")
    else:
        while rev not in IPSW:
            rev = ask("Which iPod nano 7th generation is it? Type 2012 or 2015 "
                      "(2015 came in Space Gray, Gold, Silver, Pink, Blue): ").strip()
    if ask("Install NanoApps now? [Y/n] ").strip().lower().startswith("n"):
        raise SystemExit(4)
    ipsw = get_ipsw(rev, say, near)
    app = open_updater(ipsw)
    if not app:
        say("iTunes or Apple Devices is needed for this one step. Opening the Microsoft Store")
        say("page for Apple Devices: install it, then press Enter here.")
        subprocess.run(["explorer", "ms-windows-store://pdp/?productid=9NP83LWLPZ9K"])
        ask("")
        app = open_updater(ipsw) or "Apple Devices"
    say()
    say(f"In {app}:")
    say("  1. Click the iPod (the small iPod button near the top left).")
    say("  2. Hold Shift and click  Check for Update  (or Update).")
    say("  3. In the window that opens, paste with Ctrl+V and press Enter")
    say("     (the IPSW path is already on the clipboard), then confirm Update.")
    say(f"     IPSW: {ipsw}")
    say("  4. Leave the iPod connected. It restarts by itself when done.")
    say()
    say("Waiting for the iPod to come back with NanoApps (press Ctrl+C to stop)...")
    gone_seen = False
    start = time.time()
    while time.time() - start < 45 * 60:
        time.sleep(3)
        ipods = find_ipods()
        if not ipods:
            if not gone_seen:
                say("  The iPod is updating...")
                gone_seen = True
            continue
        for d in ipods:
            if nanoapps_active(d, stub):
                say("  NanoApps is running.")
                return d
    raise IOError("the iPod did not come back with NanoApps within 45 minutes. "
                  "Finish the update in iTunes or Apple Devices, then run this installer again.")
