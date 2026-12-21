#!/usr/bin/env python3
"""Stage the NanoEmu NanoApps demo disk (emulator only; never touches hardware).

Inputs:
  --base-disk   extracted official NanoApps disk root (Apps, Data, iOS, Library)
  --app         ReadAlong .nanoapp directory or app ZIP
  --package     a ReadAlong v1 package folder (manifest.json, chapters/*)
  --out         output Files folder (passed as NANO7_FILES)

The staged disk adds `.autolaunch` with `hb.readalong` so the resident opens
ReadAlong after it registers apps. `.mock_clock` enables the clearly-labelled
demo clock inside the app (emulator has no playable stock audio for this).
"""
import argparse
import os
import json
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def copy_tree(src: Path, dst: Path):
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns(".DS_Store", "._*"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-disk", type=Path, required=True)
    ap.add_argument("--app", type=Path, required=True)
    ap.add_argument("--package", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--name", default="ReadAlong")
    ap.add_argument("--sbid", default="hb.readalong")
    ap.add_argument("--no-mock", action="store_true")
    ap.add_argument("--no-autolaunch", action="store_true")
    ap.add_argument("--no-autoopen", action="store_true")
    # The emulator gate calls this script without flags: RA_STAGE_THEME in
    # the environment stages a theme the same way (settings.cfg, as the app
    # writes it), so a run can prove a theme on the emulator (F6 Classic).
    ap.add_argument("--theme", choices=("light", "dark", "classic"),
                    default=os.environ.get("RA_STAGE_THEME") or None)
    args = ap.parse_args()

    if args.out.exists():
        shutil.rmtree(args.out)
    copy_tree(args.base_disk, args.out)

    apps = args.out / "Apps"
    apps.mkdir(parents=True, exist_ok=True)
    if args.app.is_dir():
        copy_tree(args.app, apps / f"{args.name}.nanoapp")
    elif args.app.suffix.lower() == ".zip":
        with zipfile.ZipFile(args.app) as z:
            for item in z.infolist():
                name = Path(item.filename)
                if name.is_absolute() or ".." in name.parts:
                    raise SystemExit(f"unsafe member in {args.app}: {item.filename}")
            z.extractall(apps)
    else:
        raise SystemExit(f"unsupported --app: {args.app}")

    appdir = apps / f"{args.name}.nanoapp"
    for needed in ("manifest.napp", "app.hbapp", "icon.bin"):
        if not (appdir / needed).is_file():
            raise SystemExit(f"app package missing {needed}: {appdir}")

    if not (args.package / "manifest.json").is_file():
        raise SystemExit(f"package has no manifest.json: {args.package}")
    try:
        m = json.loads((args.package / "manifest.json").read_text(encoding="utf-8"))
        book_id = m["book"]["id"]
    except Exception as exc:
        raise SystemExit(f"bad manifest.json in {args.package}: {exc}")
    lib_root = args.out / "Data/ReadAlong"
    pkg_dst = lib_root / "books" / book_id
    copy_tree(args.package, pkg_dst)
    (lib_root / "state").mkdir(parents=True, exist_ok=True)
    if args.theme:
        (lib_root / "state" / "settings.cfg").write_text(f"theme={args.theme}\n")
    if not args.no_mock:
        (lib_root / ".mock_clock").write_text("emulator demo clock only\n")
    if not args.no_autoopen:
        (lib_root / ".autoopen").write_text("0")
    if not args.no_autolaunch:
        (apps / ".autolaunch").write_text(args.sbid + "\n")
    print(f"staged emulator disk: {args.out}")
    print(f"app: {appdir}")
    print(f"book package: {pkg_dst}")
    print("autolaunch:", "off" if args.no_autolaunch else args.sbid,
          "| demo clock:", "off" if args.no_mock else "on",
          "| autoopen:", "off" if args.no_autoopen else "on",
          "| theme:", args.theme or "default")


if __name__ == "__main__":
    main()
