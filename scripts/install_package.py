#!/usr/bin/env python3
"""Safely stage one NanoApps .nanoapp package and merge it onto an iPod volume."""
from __future__ import annotations
import argparse
from pathlib import Path, PurePosixPath
import sys
import tempfile
import zipfile


def safe_extract(archive: Path, target: Path) -> None:
    target_resolved = target.resolve()
    with zipfile.ZipFile(archive) as zf:
        for info in zf.infolist():
            name = info.filename.replace('\\', '/')
            rel = PurePosixPath(name)
            if rel.is_absolute() or any(part in ('..', '') for part in rel.parts):
                raise ValueError(f'Unsafe path inside package: {info.filename!r}')
            destination = (target / Path(*rel.parts)).resolve()
            if target_resolved not in destination.parents and destination != target_resolved:
                raise ValueError(f'Package path escapes staging directory: {info.filename!r}')
        zf.extractall(target)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('--repo', required=True, type=Path)
    ap.add_argument('--package', required=True, type=Path)
    ap.add_argument('--volume', required=True, type=Path)
    ap.add_argument('--backup', required=True, type=Path)
    args = ap.parse_args()

    repo = args.repo.resolve()
    sys.path.insert(0, str(repo / 'tools'))
    from app_install import install

    if not args.volume.is_dir():
        raise SystemExit(f'iPod volume is not mounted: {args.volume}')
    if not (args.volume / 'Apps').is_dir():
        raise SystemExit(f'The target has no Apps directory: {args.volume}')
    if not args.package.is_file():
        raise SystemExit(f'Built app package not found: {args.package}')

    with tempfile.TemporaryDirectory(prefix='darwin-stage-') as tmp:
        stage = Path(tmp)
        safe_extract(args.package, stage)
        app_folders = [p for p in stage.iterdir() if p.is_dir() and p.name.lower().endswith('.nanoapp')]
        if len(app_folders) != 1:
            raise SystemExit('Expected exactly one .nanoapp folder in the package ZIP.')
        count, backup = install(stage, args.volume, args.backup)
        print(f'Installed/updated {app_folders[0].name}.')
        print(f'Installed app identities on device: {count}')
        print(f'Backup saved: {backup}')
    return 0


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f'Darwin installer error: {exc}', file=sys.stderr)
        raise SystemExit(1)
