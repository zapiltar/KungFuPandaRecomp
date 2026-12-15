#!/usr/bin/env python3
"""Read an Xbox 360 disc image (XDVDFS / "XISO") without mounting it.

    python tools/xiso.py list    <image.iso>
    python tools/xiso.py extract <image.iso> <out_dir> [--only default.xex]

Handles redump-style images (game partition at XGD2 0xFD90000, XGD3 0x2080000,
XGD1 0x18300000) and plain game-partition rips (offset 0). Read-only: the image
is never written to.
"""
import argparse
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
PARTITION_OFFSETS = (0x0, 0xFD90000, 0x2080000, 0x18300000)
ATTR_DIR = 0x10


def find_partition(f):
    for off in PARTITION_OFFSETS:
        f.seek(off + 32 * SECTOR)
        if f.read(20) == MAGIC:
            return off
    raise SystemExit("not an Xbox 360 XDVDFS image (no MICROSOFT*XBOX*MEDIA)")


def read_dir(f, base, sector, size):
    f.seek(base + sector * SECTOR)
    data = f.read(size)
    out = []
    seen = set()

    def walk(off):
        if off in seen or off + 14 > len(data):
            return
        seen.add(off)
        left, right, start, length, attr, nlen = struct.unpack_from("<HHIIBB", data, off)
        if left == 0xFFFF:  # padding
            return
        name = data[off + 14: off + 14 + nlen].decode("latin-1")
        out.append((name, start, length, attr))
        if left:
            walk(left * 4)
        if right:
            walk(right * 4)

    if size:
        walk(0)
    return out


def walk_tree(f, base, sector, size, prefix=""):
    for name, start, length, attr in sorted(read_dir(f, base, sector, size), key=lambda e: e[0].lower()):
        path = f"{prefix}{name}"
        if attr & ATTR_DIR:
            yield path + "/", start, length, True
            yield from walk_tree(f, base, start, length, path + "/")
        else:
            yield path, start, length, False


def open_image(path):
    f = open(path, "rb")
    base = find_partition(f)
    f.seek(base + 32 * SECTOR + 20)
    root_sector, root_size = struct.unpack("<II", f.read(8))
    return f, base, root_sector, root_size


def cmd_list(args):
    f, base, rs, rz = open_image(args.image)
    print(f"# game partition at 0x{base:X}")
    total = 0
    for path, start, length, is_dir in walk_tree(f, base, rs, rz):
        if not is_dir:
            total += length
        print(f"{'<dir>' if is_dir else length:>12}  {path}")
    print(f"# {total / 2**20:.1f} MiB in files")


def cmd_extract(args):
    f, base, rs, rz = open_image(args.image)
    only = {o.lower() for o in (args.only or [])}
    for path, start, length, is_dir in walk_tree(f, base, rs, rz):
        if only and path.lower() not in only:
            continue
        dest = os.path.join(args.out, *path.rstrip("/").split("/"))
        if is_dir:
            os.makedirs(dest, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        f.seek(base + start * SECTOR)
        remaining = length
        with open(dest, "wb") as o:
            while remaining:
                chunk = f.read(min(remaining, 8 << 20))
                if not chunk:
                    raise SystemExit(f"short read in {path}")
                o.write(chunk)
                remaining -= len(chunk)
        print(f"{length:>12}  {path}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("list"); a.add_argument("image"); a.set_defaults(fn=cmd_list)
    b = sub.add_parser("extract"); b.add_argument("image"); b.add_argument("out")
    b.add_argument("--only", action="append", help="extract just this path (repeatable)")
    b.set_defaults(fn=cmd_extract)
    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
