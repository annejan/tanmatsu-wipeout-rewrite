#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
"""Makes the folder wipeout/ for the SD card from the player's own disc.

    prepare_data.py <disc.cue> <output folder>

The disc is the PlayStation's NTSC version as a .cue with .bin files
(MODE2/2352). Needs a C compiler for the music and ffmpeg for the intro;
without them the game runs without music or intro.

wipEout Rewrite wants two menu models of the PC version, leeg.prm and
msdos.prm. The disc has the same kind of models in class.prm and champ.prm,
but lit by the PlayStation. The light goes into the colours here.
"""

import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LIBS = os.path.join(HERE, "../../components/wipeout/wipeout-rewrite/src/libs")
SECTOR = 2352


def read_cue(path):
    """[(file, type, sectors before INDEX 01)]"""
    tracks, name = [], None
    with open(path, encoding="latin1") as cue:
        for line in cue:
            if m := re.match(r'\s*FILE\s+"([^"]+)"', line):
                name = os.path.join(os.path.dirname(os.path.abspath(path)), os.path.basename(m[1]))
            elif m := re.match(r"\s*TRACK\s+\d+\s+(\S+)", line):
                tracks.append([name, m[1], 0])
            elif m := re.match(r"\s*INDEX\s+01\s+(\d+):(\d+):(\d+)", line):
                tracks[-1][2] = (int(m[1]) * 60 + int(m[2])) * 75 + int(m[3])
    if len({t[0] for t in tracks}) != len(tracks):
        sys.exit("This .cue has several tracks in one file. Use one .bin for each track.")
    return tracks


class Disc:
    def __init__(self, path):
        self.f = open(path, "rb")
        pvd = self.data(16, 2048)
        if pvd[1:6] != b"CD001":
            sys.exit("%s: no MODE2/2352 file system" % path)
        self.files = {}
        self.walk(pvd[156:190], "")

    def data(self, lba, size):
        out = bytearray()
        for i in range((size + 2047) // 2048):
            self.f.seek((lba + i) * SECTOR + 24)
            out += self.f.read(2048)
        return bytes(out[:size])

    def raw(self, lba, size):
        self.f.seek(lba * SECTOR)
        return self.f.read((size + 2047) // 2048 * SECTOR)

    def walk(self, record, path):
        d = self.data(*struct.unpack("<I4xI", record[2:14]))
        p = 0
        while p < len(d):
            n = d[p]
            if n == 0:
                p = (p // 2048 + 1) * 2048
                continue
            r = d[p : p + n]
            p += n
            name = r[33 : 33 + r[32]]
            if name in (b"\0", b"\1"):
                continue
            name = name.decode("latin1").split(";")[0].lower()
            if not re.fullmatch(r"[a-z0-9_.]+", name) or name.startswith("."):
                continue
            if r[25] & 2:
                self.walk(r, path + name + "/")
            else:
                self.files[path + name] = struct.unpack("<I4xI", r[2:14])


# Bytes of a primitive by type, for the types of the menu models.
PRIM = {1: 16, 2: 28, 3: 16, 4: 32, 5: 24, 6: 36, 7: 28, 8: 44, 16: 28, 18: 36}


LIGHT = {21: 16, 22: 28}  # directional and point light


def bake_lights(b):
    """The objects of a .prm, with LSG3 and LSG4 (lit) as G3 and G4."""
    light = (-0.45, -0.6, -0.66)
    objects = []
    p = 0
    while p + 144 <= len(b):
        if b[p : p + 6] == b"LIGHTS":
            p += 144 + sum(LIGHT[t] for t in light_types(b, p))
            continue
        nv, nn, np = (struct.unpack(">h", b[p + o : p + o + 2])[0] for o in (16, 24, 32))
        head = bytearray(b[p : p + 144])
        head[24:26] = b"\0\0"
        p += 144
        vertices = b[p : p + 8 * nv]
        p += 8 * nv
        normals = [struct.unpack(">3h", b[p + 8 * i : p + 8 * i + 6]) for i in range(nn)]
        p += 8 * nn
        out = bytearray()

        def shade(normal, color):
            length = math.sqrt(sum(c * c for c in normal)) or 1.0
            lit = 0.45 + 0.75 * max(0.0, sum(a * b for a, b in zip(normal, light)) / length)
            return bytes(min(255, int(c * lit)) for c in color[:3]) + b"\0"

        for _ in range(np):
            t, flag = struct.unpack(">2h", b[p : p + 4])
            size = PRIM[t]
            if t in (16, 18):
                n = 3 if t == 16 else 4
                idx = struct.unpack(">%dh" % (2 * n), b[p + 4 : p + 4 + 4 * n])
                out += struct.pack(">2h%dh" % n, 5 if n == 3 else 7, flag, *idx[:n])
                out += b"\0\0" if n == 3 else b""
                colors = p + 4 + 4 * n
                for i in range(n):
                    out += shade(normals[idx[n + i]], b[colors + 4 * i : colors + 4 * i + 4])
            else:
                out += b[p : p + size]
            p += size
        objects.append(bytes(head) + vertices + bytes(out))
    return objects


def light_types(b, p):
    types, q = [], p + 144
    for _ in range(struct.unpack(">h", b[p + 32 : p + 34])[0]):
        t = struct.unpack(">h", b[q : q + 2])[0]
        types.append(t)
        q += LIGHT[t]
    return types


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    tracks = read_cue(sys.argv[1])
    out = os.path.join(sys.argv[2], "wipeout")
    disc = Disc(tracks[0][0])
    if "wipeout/common/allsh.prm" not in disc.files:
        sys.exit("This disc has no wipEout on it.")

    def write(name, data):
        path = os.path.join(out, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)

    count = 0
    for name, where in disc.files.items():
        if name.startswith("wipeout/"):
            write(name[len("wipeout/") :], disc.data(*where))
            count += 1
    print("%d files" % count)

    def model(name):
        return bake_lights(disc.data(*disc.files["wipeout/common/" + name]))

    no_textures = bytes(8)  # no images, and the end mark of the LZSS data
    venom, rapier = model("class.prm")
    write("common/leeg.prm", venom + rapier)
    write("common/leeg.cmp", no_textures)
    a, b, c = model("champ.prm")
    # championship, quit, single race, options. The disc has no model for
    # "quit": the third one is there twice.
    write("common/msdos.prm", a + c + b + c)
    write("common/msdos.cmp", no_textures)
    print("menu models")

    with tempfile.TemporaryDirectory() as tmp:
        cc = shutil.which("cc") or shutil.which("gcc")
        music = [t for t in tracks if t[1] == "AUDIO"]
        if cc and music:
            tool = os.path.join(tmp, "wav2qoa")
            subprocess.run([cc, "-O3", "-w", "-I", LIBS, os.path.join(HERE, "wav2qoa.c"), "-o", tool], check=True)
            os.makedirs(os.path.join(out, "music"), exist_ok=True)
            jobs = [
                subprocess.Popen([tool, t[0], str(t[2] * SECTOR), os.path.join(out, "music/track%02d.qoa" % (i + 1))])
                for i, t in enumerate(music)
            ]
            if any([j.wait() for j in jobs]):
                sys.exit("The music failed.")
            print("%d music tracks" % len(music))
        else:
            print("No music: no C compiler or no audio tracks")

        videos = [n for n in disc.files if n.endswith((".av", ".str"))]
        if videos and shutil.which("ffmpeg"):
            stream = os.path.join(tmp, "intro.str")
            with open(stream, "wb") as f:
                f.write(disc.raw(*disc.files[videos[0]]))
            # The game draws it over the whole screen: the bars keep the shape.
            subprocess.run(
                ["ffmpeg", "-v", "error", "-y", "-f", "psxstr", "-i", stream,
                 "-vf", "pad=320:240:0:(oh-ih)/2", "-r", "15", "-strict", "unofficial", "-c:v", "mpeg1video", "-b:v", "1000k",
                 "-maxrate", "1200k", "-bufsize", "400k", "-bf", "0", "-c:a", "mp2", "-ar", "44100", "-ac", "2",
                 "-b:a", "128k", "-f", "mpeg", os.path.join(out, "intro.mpeg")],
                check=True,
            )
            print("intro")
        else:
            print("No intro: no ffmpeg")


if __name__ == "__main__":
    main()
