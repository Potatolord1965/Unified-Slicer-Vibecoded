#!/usr/bin/env python3
"""Packs the plugin and the built service into the .whl that Unified Slicer installs.

    build_wheel.py <service folder> <output folder>
"""
import base64
import gzip
import hashlib
import io
import re
import sys
import tarfile
import zipfile
from pathlib import Path

here = Path(__file__).resolve().parent
service, out = Path(sys.argv[1]), Path(sys.argv[2])
package = here / "unified_printer_link"
version = re.search(r'__version__ = "([^"]+)"', (package / "__init__.py").read_text()).group(1)
info = f"unified_printer_link-{version}.dist-info"


def plain(entry):
    """The same file gives the same package, whoever builds it."""
    entry.uid = entry.gid = entry.mtime = 0
    entry.uname = entry.gname = "root"
    return entry


tar = io.BytesIO()
with tarfile.open(fileobj=tar, mode="w") as t:
    for f in sorted(p for p in service.rglob("*") if p.is_file()):
        t.add(f, f"unified-printer-link/{f.relative_to(service).as_posix()}", filter=plain)

files = {f"unified_printer_link/{f.name}": f.read_bytes() for f in sorted(package.iterdir()) if f.is_file()}
files["unified_printer_link/unified-printer-link.tar.gz"] = gzip.compress(tar.getvalue(), mtime=0)
files[f"{info}/METADATA"] = f"""Metadata-Version: 2.1
Name: Printers in Home Assistant
Version: {version}
Summary: Shows your printers in Home Assistant, with voice commands and announcements, even when Unified Slicer is closed.
Author: Unified Slicer contributors
License: AGPL-3.0-only
Requires-Python: >=3.12
""".encode()
files[f"{info}/WHEEL"] = b"Wheel-Version: 1.0\nGenerator: build_wheel.py\nRoot-Is-Purelib: true\nTag: py3-none-any\n"
files[f"{info}/top_level.txt"] = b"unified_printer_link\n"


def digest(data):
    return base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()


record = "".join(f"{n},sha256={digest(d)},{len(d)}\n" for n, d in files.items()) + f"{info}/RECORD,,\n"
files[f"{info}/RECORD"] = record.encode()

out.mkdir(parents=True, exist_ok=True)
wheel = out / f"unified_printer_link-{version}-py3-none-any.whl"
with zipfile.ZipFile(wheel, "w", zipfile.ZIP_DEFLATED) as z:
    for name, data in files.items():
        z.writestr(zipfile.ZipInfo(name, (2020, 1, 1, 0, 0, 0)), data, zipfile.ZIP_DEFLATED)
print(wheel)
