#!/usr/bin/env python3
"""Writes the file list of a release package, which lets the in-app updater download only the
files that changed (docs/HLSD/updater.md). release_unified.yml signs the result.

Usage: make_update_file_list.py <UnifiedSlicer-X.Y.Z-win64.zip> <output>

The first line names the package and its SHA-256. Every other line is one file:
<sha256> <crc32> <deflate|store> <offset of its data in the package> <packed size> <size> <path>
with the path relative to the install folder. PartialUpdate.cpp and apply_update.ps1 read it.
"""
import hashlib
import os
import struct
import sys
import zipfile
import zlib

MAGIC = "unified-slicer-files-1"
METHODS = {zipfile.ZIP_STORED: "store", zipfile.ZIP_DEFLATED: "deflate"}


def file_lines(package):
    with zipfile.ZipFile(package) as archive, open(package, "rb") as raw:
        entries = [e for e in archive.infolist() if not e.is_dir()]
        tops = {e.filename.split("/", 1)[0] for e in entries}
        # The install folder is the zip root or a single folder in it, as in apply_update.ps1.
        if "unified-slicer.exe" in (e.filename for e in entries):
            prefix = ""
        elif len(tops) == 1:
            prefix = tops.pop() + "/"
        else:
            sys.exit(f"{package}: no unified-slicer.exe at the root and more than one top-level folder")
        seen = set()
        for e in entries:
            path = e.filename[len(prefix):]
            if not path.isascii() or path.lower() in seen:
                sys.exit(f"{e.filename}: the name is not ASCII, or differs from another only in case")
            seen.add(path.lower())
            raw.seek(e.header_offset)
            header = raw.read(30)
            name_len, extra_len = struct.unpack("<HH", header[26:30])
            offset = e.header_offset + 30 + name_len + extra_len
            # Read back the way the app does, so a wrong offset fails the release, not the update.
            raw.seek(offset)
            data = raw.read(e.compress_size)
            if e.compress_type == zipfile.ZIP_DEFLATED:
                data = zlib.decompress(data, -15)
            if e.compress_type not in METHODS or len(data) != e.file_size or zlib.crc32(data) != e.CRC:
                sys.exit(f"{e.filename}: its data can't be read from offset {offset}")
            yield (f"{hashlib.sha256(data).hexdigest()} {e.CRC:08x} {METHODS[e.compress_type]} "
                   f"{offset} {e.compress_size} {e.file_size} {path}\n")
        if "unified-slicer.exe" not in seen:
            sys.exit(f"{package}: unified-slicer.exe is missing")


def main():
    package, output = sys.argv[1:]
    digest = hashlib.sha256()
    with open(package, "rb") as f:
        while chunk := f.read(1 << 20):
            digest.update(chunk)
    with open(output, "w", encoding="ascii", newline="\n") as out:
        out.write(f"{MAGIC} {digest.hexdigest()} {os.path.basename(package)}\n")
        out.writelines(file_lines(package))


if __name__ == "__main__":
    main()
