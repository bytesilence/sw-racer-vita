#!/usr/bin/env python3
"""Prepare the game data of your own Star Wars Episode I: Racer (GOG, English) for the PS Vita port.

The Vita port reads the original game files directly. This tool
  1. checks that the installation is the supported version (English GOG release),
  2. verifies every file against GOG's own checksum list (goggame-1288119483.hashdb), if present,
  3. copies exactly the files the port needs into a folder SW_RACER that you copy to ux0:data/ on the Vita: the game
     data, GOG's default settings and starting pilot, and your own PC progress only with --with-saves.

Nothing is downloaded and nothing is changed in your installation. Only the Python standard library is used
(Python 3.8 or newer; Windows, macOS and Linux).

Usage:
    python3 prepare_game_data.py "C:/GOG Games/STAR WARS Racer"
    python3 prepare_game_data.py "C:/GOG Games/STAR WARS Racer" --output D:/vita --with-saves
"""

import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import zipfile

EXE_NAME = "SWEP1RCR.EXE"
# English GOG release, build 51219387389185305 (same executable as the SW_RACER_RE reference). GOG's offline installer
# of this build is "1.0 hotfix3 (20791)". Older GOG builds (for example 51175905610599688) have another executable.
SUPPORTED_EXE_MD5 = {"e1fcf50c8de2dbef70e6ad8e09371322": "GOG, English, build 51219387389185305"}
GOG_INFO_NAME = "goggame-1288119483.info"
HASHDB_NAME = "goggame-1288119483.hashdb"
HASHDB_RECORD = 1056  # 1024 bytes path (zero padded, backslashes) + 32 bytes MD5 as hex text
# Written by the GOG installer, but not part of its checksum list: default settings the game expects.
INSTALLER_FILES = ("data/config/current/",)
CONFIG_DIR = "data/config/current"
# Where innoextract puts these files when the GOG installer is extracted instead of run.
EXTRACTED_SAVE_ROOTS = ("__support/save", "app/__support/save")
# Pilots (NAME.sav) and records/progress (tgfd.dat). Your own PC progress is copied only with --with-saves.
SAVE_DIR = "data/player/"
# The starting state the GOG installer ships in data/player: pilot ANAKIN and the default records. Always copied when
# unchanged, like a fresh installation. MD5 from a fresh, never started installation of build 51219387389185305.
GOG_START_FILES = {"data/player/anakin.sav": "a476d74528a7954e83681f617846b037",
                   "data/player/tgfd.dat": "4203354714991ee6d98238f5c976c39b"}
OUTPUT_FOLDER = "SW_RACER"


def fail(message):
    print("ERROR: " + message, file=sys.stderr)
    sys.exit(1)


def md5_of(path):
    digest = hashlib.md5()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def read_hashdb(path):
    """Return {relative path with '/': md5} from GOG's checksum list (a zip with one binary table)."""
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        if len(names) != 1:
            raise ValueError("unexpected content")
        table = archive.read(names[0])
    if len(table) < 12:
        raise ValueError("too short")
    _, _, count = struct.unpack_from("<III", table, 0)
    if len(table) != 12 + count * HASHDB_RECORD:
        raise ValueError("unexpected size")
    entries = {}
    for index in range(count):
        record = table[12 + index * HASHDB_RECORD:12 + (index + 1) * HASHDB_RECORD]
        name = record[:1024].split(b"\0", 1)[0].decode("latin-1").replace("\\", "/")
        entries[name] = record[1024:].decode("ascii").lower()
    return entries


def list_files(root):
    """All regular files below root as relative paths with '/', hidden files (.DS_Store, ...) left out."""
    found = []
    for directory, folders, files in os.walk(root):
        folders[:] = sorted(f for f in folders if not f.startswith("."))
        for name in sorted(files):
            if name.startswith("."):
                continue
            found.append(os.path.relpath(os.path.join(directory, name), root).replace(os.sep, "/"))
    return found


def gog_build_id(game):
    """GOG's build number from goggame-1288119483.info, or "unknown"."""
    for folder in (game, os.path.join(game, "app")):  # app/: installer extracted with innoextract
        try:
            with open(os.path.join(folder, GOG_INFO_NAME), encoding="utf-8") as stream:
                return str(json.load(stream).get("buildId", "unknown"))
        except (OSError, ValueError):
            continue
    return "unknown"


def main():
    parser = argparse.ArgumentParser(
        description="Check your GOG copy of Star Wars Episode I: Racer and prepare its data for the PS Vita port.")
    parser.add_argument("game", help="GOG installation folder (contains SWEP1RCR.EXE and data/)")
    parser.add_argument("--output", default=".", help="where to create the folder SW_RACER (default: current folder)")
    parser.add_argument("--with-saves", action="store_true",
                        help="also copy your PC pilots and progress (data/player) to continue on the Vita")
    parser.add_argument("--part-of-build", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--force", action="store_true", help="replace an existing SW_RACER folder in the output folder")
    args = parser.parse_args()
    sys.stdout.reconfigure(line_buffering=True)  # progress and errors in the right order, also when piped

    game = os.path.abspath(args.game)
    exe = os.path.join(game, EXE_NAME)
    if not os.path.isfile(exe) or not os.path.isdir(os.path.join(game, "data")):
        fail("%s and data/ not found in %s. Pass the folder of the GOG installation." % (EXE_NAME, game))

    print("Checking %s ..." % EXE_NAME)
    exe_md5 = md5_of(exe)
    if exe_md5 not in SUPPORTED_EXE_MD5:
        fail("unsupported game build (MD5 %s, GOG build %s). The port supports only: %s.\n"
             "Update the game in GOG Galaxy, or download the current offline installer (\"1.0 hotfix3 (20791)\") "
             "from your GOG library and install or extract it."
             % (exe_md5, gog_build_id(game), ", ".join(SUPPORTED_EXE_MD5.values())))
    print("  %s" % SUPPORTED_EXE_MD5[exe_md5])

    files = list_files(os.path.join(game, "data"))
    files = ["data/" + name for name in files]
    hashdb_path = os.path.join(game, HASHDB_NAME)
    expected = None
    if os.path.isfile(hashdb_path):
        try:
            expected = {name: md5 for name, md5 in read_hashdb(hashdb_path).items() if name.lower().startswith("data/")}
        except (ValueError, zipfile.BadZipFile, UnicodeDecodeError) as error:
            fail("%s is damaged (%s). Repair the installation in GOG Galaxy or reinstall." % (HASHDB_NAME, error))
    else:
        print("WARNING: %s not found, the data files cannot be verified." % HASHDB_NAME)

    selected, skipped_saves, unknown, start_files, own_saves = [], [], [], [], []
    by_lower = {name.lower(): name for name in files}
    if expected is not None:
        missing = [name for name in expected if name.lower() not in by_lower]
        if missing:
            fail("%d game files are missing, e.g. %s. Repair the installation in GOG Galaxy or reinstall."
                 % (len(missing), missing[0]))
        print("Verifying %d data files ..." % len(expected))
        damaged = []
        for number, (name, md5) in enumerate(sorted(expected.items()), 1):
            if md5_of(os.path.join(game, by_lower[name.lower()])) != md5:
                damaged.append(by_lower[name.lower()])
            if number % 500 == 0:
                print("  %d/%d" % (number, len(expected)))
        if damaged:
            fail("%d game files differ from the GOG release, e.g. %s. Repair the installation or remove mods."
                 % (len(damaged), damaged[0]))
        print("  all files match the GOG release")
        listed = {name.lower() for name in expected}
    for name in files:
        lower = name.lower()
        if lower.startswith(SAVE_DIR):
            if GOG_START_FILES.get(lower) == md5_of(os.path.join(game, *name.split("/"))):
                start_files.append(name)
                selected.append(name)
            elif args.with_saves:
                own_saves.append(name)
                selected.append(name)
            else:
                skipped_saves.append(name)
        elif expected is None or lower in listed or lower.startswith(INSTALLER_FILES):
            selected.append(name)
        else:
            unknown.append(name)

    target_root = os.path.join(os.path.abspath(args.output), OUTPUT_FOLDER)
    if os.path.exists(target_root):
        if not args.force:
            fail("%s already exists. Remove it or pass --force." % target_root)
        shutil.rmtree(target_root)
    print("Copying to %s ..." % target_root)
    total = 0
    for name in [EXE_NAME] + selected:
        source = os.path.join(game, *name.split("/"))
        target = os.path.join(target_root, *name.split("/"))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(source, target)
        total += os.path.getsize(target)
    # Default settings and starting files: written by the GOG installer. An installer extracted with innoextract keeps
    # them in __support/save instead.
    extra = []

    def take_extracted(relative, accept):
        for root in EXTRACTED_SAVE_ROOTS:
            source_dir = os.path.join(game, *root.split("/"), *relative.split("/"))
            if not os.path.isdir(source_dir):
                continue
            taken = []
            for name in sorted(os.listdir(source_dir)):
                source = os.path.join(source_dir, name)
                if os.path.isfile(source) and not name.startswith(".") and accept(relative + "/" + name, source):
                    target = os.path.join(target_root, *relative.split("/"), name)
                    os.makedirs(os.path.dirname(target), exist_ok=True)
                    shutil.copyfile(source, target)
                    taken.append((relative + "/" + name, os.path.getsize(target)))
            if taken:
                print("Took %d files of %s from %s." % (len(taken), relative, root))
            return taken
        return []

    config_files = [name for name in selected if name.lower().startswith(CONFIG_DIR + "/")]
    if not config_files:
        extra += take_extracted(CONFIG_DIR, lambda name, source: True)
        config_files = [name for name, _ in extra]
    chosen = {name.lower() for name in selected}
    missing_start = [name for name in GOG_START_FILES if name not in chosen]
    if missing_start:
        taken = take_extracted(SAVE_DIR.rstrip("/"), lambda name, source: name.lower() in missing_start
                               and GOG_START_FILES[name.lower()] == md5_of(source))
        start_files += [name for name, _ in taken]
        extra += taken
    total += sum(size for _, size in extra)
    if not config_files:
        print("WARNING: the default settings (%s) were not found. They come from the GOG installer: install the game "
              "with it (or extract it with innoextract) and run this tool again." % CONFIG_DIR)
    # The game writes pilots and settings here; keep the folders even when they are empty.
    for folder in ("data/player", "data/config/current"):
        os.makedirs(os.path.join(target_root, *folder.split("/")), exist_ok=True)

    print("Done: %d files, %.0f MB." % (1 + len(selected) + len(extra), total / 1e6))
    if start_files:
        print("Included GOG's starting pilot and records (%d files in data/player), as in a fresh installation."
              % len(start_files))
    if own_saves:
        print("Included %d files of your own PC pilots and progress (data/player)." % len(own_saves))
    if skipped_saves:
        print("Left out %d files of your own PC progress (data/player). Pass --with-saves to take them along."
              % len(skipped_saves))
    if unknown:
        print("Left out %d files that are not part of the GOG release, e.g. %s." % (len(unknown), unknown[0]))
    if not args.part_of_build:
        print()
        print("Next: copy the folder %s to ux0:data/ on the Vita (VitaShell, USB is faster than FTP)." % OUTPUT_FOLDER)
        print("It must look like this: ux0:data/%s/%s and ux0:data/%s/data/..." % (OUTPUT_FOLDER, EXE_NAME, OUTPUT_FOLDER))


if __name__ == "__main__":
    main()
