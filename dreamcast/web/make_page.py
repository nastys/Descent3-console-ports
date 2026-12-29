#!/usr/bin/env python3
"""Makes a web page with which anyone can make disc images from their copy of the game. The page has the program in it, and
what comes with the source code for the demo, but none of the retail game's files or the demo's, and needs no server.

usage: make_page.py [--source <address of the source code>] <build directory> <output.html>

Needs KallistiOS's makeip. LOGO can be the path of an .mr file, as for make_disc.sh. Whoever publishes the page has to offer
the source code of the program that is in it, as the GPL demands, which --source is for.
"""
import argparse
import base64
import gzip
import html
import json
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
import demo_data  # noqa: E402

parser = argparse.ArgumentParser()
parser.add_argument("--source")
parser.add_argument("build")
parser.add_argument("output")
args = parser.parse_args()
if "KOS_BASE" not in os.environ:
    sys.exit("source the KallistiOS environ.sh first")
here = os.path.dirname(os.path.abspath(__file__))
makeip = os.environ["KOS_BASE"] + "/utils/makeip/"
disc = os.path.join(args.build, "disc")


def read(path):
    with open(path, "rb") as f:
        return f.read()


files = [("1ST_READ.BIN", read(disc + "/descent3.bin"))]
with tempfile.TemporaryDirectory() as temp:
    logo = os.environ.get("LOGO", makeip + "rsrc/iplogos/kos.mr")
    subprocess.run([makeip + "makeip", "-f", "-g", "DESCENT 3", "-c", "HOMEBREW", "-l", logo, temp + "/IP.BIN"],
                   check=True, stdout=subprocess.DEVNULL)
    files.append(("IP.BIN", read(temp + "/IP.BIN")))
    subprocess.run(["sh", here + "/../licenses.sh", temp + "/CREDITS.TXT"], check=True)
    files.append(("CREDITS.TXT", read(temp + "/CREDITS.TXT")))
    hog = "d3-dreamcast.hog"
    subprocess.run([sys.executable, here + "/../hog_index.py", f"{disc}/{hog}", temp + "/idx"], check=True)
    files += [(hog, read(f"{disc}/{hog}")), (hog + ".idx", read(temp + "/idx"))]
for folder in ("data", "netgames", "online"):
    for path, dirs, names in os.walk(f"{disc}/{folder}"):
        dirs.sort()
        files += [(os.path.relpath(os.path.join(path, n), disc), read(os.path.join(path, n))) for n in sorted(names)]
# The demo needs these. See demo_data.py.
demohog = here + "/../../scripts/data/demohog"
for name in demo_data.changed_files():
    files.append(("demo/" + name, read(f"{demohog}/{name}")))

data = json.dumps([(name, len(content)) for name, content in files]).encode() + b"\n" + b"".join(c for _, c in files)
page = read(here + "/disc_maker.html").decode()
source = f'<a href="{html.escape(args.source)}">Get its source code</a>.' if args.source else ""
for mark, text in (("__SOURCE__", source), ("__CORE__", read(here + "/disc_maker.js").decode()),
                   ("__PROGRAM__", base64.b64encode(gzip.compress(data, 9, mtime=0)).decode())):
    assert page.count(mark) == 1
    page = page.replace(mark, text)
with open(args.output, "w") as f:
    f.write(page)
print(f"{args.output}: {len(page) / 1e6:.1f} MB")
