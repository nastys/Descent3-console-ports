#!/usr/bin/env python3
"""Writes the .idx file for a HOG file, which holds the first bytes of every file in it.

The game reads the headers of all its textures and sounds when it starts. Spread over the disc that would take a
seek for each one, so this puts them next to each other. The tables of all objects (*.gam), which it reads from
beginning to end, follow in compressed form: 7.6 MB of Mercenary's become 0.4 MB. See hog_io.cpp for the reader.

usage: hog_index.py <file.hog> <output.idx>
"""
import struct
import sys

HEAD_SIZE = 96
CHUNK_SIZE = 32 * 1024  # as in hog_io.cpp


def length_bytes(n):
    """What follows the 4 bits of a length"""
    return b"" if n < 15 else b"\xff" * ((n - 15) // 255) + bytes([(n - 15) % 255])


def pack(data):
    """Compresses in the format which Unpack() in hog_io.cpp describes"""
    out = bytearray()
    last = {}  # position of the last 4 bytes with this value
    pos = literals = 0
    while pos + 4 <= len(data):
        key = data[pos : pos + 4]
        match = last.get(key)
        last[key] = pos
        if match is None:
            pos += 1
            continue
        length = 4
        step = 256
        while step:  # compares large pieces while it can
            if pos + length + step <= len(data) and (
                data[match + length : match + length + step] == data[pos + length : pos + length + step]
            ):
                length += step
            else:
                step //= 2
        n = pos - literals
        out.append(min(n, 15) << 4 | min(length - 4, 15))
        out += length_bytes(n) + data[literals:pos] + struct.pack("<H", pos - match) + length_bytes(length - 4)
        pos += length
        literals = pos
    n = len(data) - literals
    if n:
        out.append(min(n, 15) << 4)
        out += length_bytes(n) + data[literals:]
    return bytes(out)


def main():
    with open(sys.argv[1], "rb") as hog:
        size = hog.seek(0, 2)
        hog.seek(0)
        if hog.read(4) != b"HOG2":
            sys.exit(f"{sys.argv[1]} is not a HOG file")
        count, offset = struct.unpack("<II", hog.read(8))
        hog.seek(4 + 64)
        table = hog.read(count * 48)
        offsets, known, heads, packed = [], [], [], []
        for i in range(count):
            length = struct.unpack_from("<I", table, i * 48 + 40)[0]
            hog.seek(offset)
            head = hog.read(min(length, HEAD_SIZE))
            offsets.append(offset)
            known.append(len(head))
            heads.append(head.ljust(HEAD_SIZE, b"\0"))
            name = table[i * 48 : i * 48 + 36].split(b"\0")[0]
            if name.lower().endswith(b".gam") and length:
                hog.seek(offset)
                data = hog.read(length)
                chunks = [pack(data[at : at + CHUNK_SIZE]) for at in range(0, length, CHUNK_SIZE)]
                starts = [sum(len(c) for c in chunks[:k]) for k in range(len(chunks) + 1)]
                packed.append(struct.pack(f"<II{len(starts)}I", offset, length, *starts) + b"".join(chunks))
            offset += length
    with open(sys.argv[2], "wb") as out:
        out.write(struct.pack("<4sIII", b"HIDX", size, count, HEAD_SIZE))
        out.write(struct.pack(f"<{count}I", *offsets) + bytes(known) + b"".join(heads))
        out.write(struct.pack("<I", len(packed)) + b"".join(packed))


main()
