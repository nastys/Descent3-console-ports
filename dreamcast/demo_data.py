#!/usr/bin/env python3
"""Makes the game data directory of the demo, for make_disc.sh, from the installer of Loki's demo for Linux.

usage: demo_data.py <descent3-demo.run> <output directory>

The installer (45 MB) is no longer on Loki's server, but is kept by the Internet Archive, in ftp.lokigames.com.zip of the item
"ftp.lokigames.com", as updates/loki_demos/descent3-demo.run.

The program looks for the files of the retail game, so they get those names here. The changes that Loki made for its demo are
in scripts/data/demohog, and go in extra.hog. The level gets a mission file of its own.
"""
import gzip
import hashlib
import io
import os
import struct
import sys
import tarfile

SHA256 = "9304dff200a062bb5bd1fa69517b5cc6c19db0a63c06b2084f05c98c9eca786c"
SCRIPT_LINES = 174  # what comes before the archive
LEFT_OUT = {"polaris", "thecore", "taurus", "level1"}  # multiplayer levels, and the one that goes in its own mission
MISSION = b"""NAME                    Demo
NUMLEVELS               1
SINGLE                  YES

LEVEL                   1
BRIEFING                Level1.brf
SCORE                   Level1.omf
MINE                    level1.d3l
PROGRESS                l1load.ogf

BRANCH                  1
""".replace(b"\n", b"\r\n")


def read_hog(data):
    count, offset = struct.unpack_from("<II", data, 4)
    files = {}
    for i in range(count):
        name, _, size, _ = struct.unpack_from("<36sIII", data, 68 + i * 48)
        files[name.split(b"\0")[0].decode().lower()] = data[offset : offset + size]
        offset += size
    return files


def write_hog(path, files):
    names = sorted(files, key=str.lower)  # the game searches them this way
    with open(path, "wb") as out:
        out.write(b"HOG2" + struct.pack("<II", len(names), 68 + len(names) * 48) + b"\xff" * 56)
        for name in names:
            out.write(struct.pack("<36sIII", name.encode(), 0, len(files[name]), 0))
        for name in names:
            out.write(files[name])


def changed_files():
    """The files in scripts/data/demohog which go in extra.hog"""
    return [
        name
        for name in sorted(os.listdir(os.path.dirname(os.path.abspath(__file__)) + "/../scripts/data/demohog"))
        if not name.endswith(".txt") and name.lower().split(".")[0] not in LEFT_OUT
    ]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        installer = f.read()
    if hashlib.sha256(installer).hexdigest() != SHA256:
        sys.exit(f"{sys.argv[1]} is not the descent3-demo.run that this was made for")
    out = sys.argv[2]
    os.makedirs(out + "/missions", exist_ok=True)

    archive = tarfile.open(fileobj=io.BytesIO(installer.split(b"\n", SCRIPT_LINES)[SCRIPT_LINES]))
    data = {}
    for name in ("d3demo.hog", "extra13.hog", "ppics.hog"):
        data[name] = gzip.decompress(archive.extractfile("data/demos/descent3_demo/" + name).read())
        with open(f"{out}/{name.replace('d3demo', 'd3')}", "wb") as f:
            f.write(data[name])
    demo = read_hog(data["d3demo.hog"])

    changed = {"mainmenu.ogf": demo["demomenu.ogf"]}
    for name in changed_files():
        with open(os.path.dirname(os.path.abspath(__file__)) + "/../scripts/data/demohog/" + name, "rb") as f:
            changed[name] = f.read()
    write_hog(out + "/extra.hog", changed)
    write_hog(out + "/missions/demo.mn3", {"demo.msn": MISSION, "level1.d3l": demo["level1.d3l"]})


if __name__ == "__main__":
    main()
