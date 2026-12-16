#!/usr/bin/env python3
"""Make the shader recipe the app uses to fill the game's shader storage at build time.

The SDK stores every shader (Xenos microcode) and pipeline (render state) the game has used in
files/user/cache/shaders/shareable/415607F2.xsh and 415607F2.fbo.vk.xpso, and compiles them all
when the game starts. A new install starts with empty files, so each new effect stalls the game
the first time it is drawn.

This script reads those files from a device that has played the game, finds each shader in the
disc's global.str (zlib, after a 20 byte header) or in the decrypted executable image, and writes
a recipe: for each shader, where it is, which vertex fetch fields the game fills in at run time
(data format, stride, offset; the disc copy has them zero) and a CRC32 to check the result. The
recipe holds no shader code. The app rebuilds the shaders from the player's own disc (the image
comes from the on-device codegen, REXGLUE_DUMP_IMAGE).

Shaders found in neither (made in memory) are left out, and so are the pipelines that use them:
those still compile when first drawn.

usage: shader_recipe.py <disc.iso> <default.image.bin> <out.bin> <dir with .xsh and .fbo.vk.xpso>...
"""
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xiso  # noqa: E402

TITLE = "415607F2"
SOURCE = "global.str"
SOURCE_SKIP = 20
RECIPE_VERSION = 2
SOURCE_DISC, SOURCE_IMAGE = 0, 1
PIPELINE_RECORD = 68


def read_xsh(path):
    d = open(path, "rb").read()
    header, p, shaders = d[:8], 8, {}
    while p + 12 <= len(d):
        h, bits = struct.unpack_from("<QI", d, p)
        n = (bits & 0x7FFFFFFF) * 4
        if p + 12 + n > len(d):
            break
        shaders[h] = (bits, d[p + 12:p + 12 + n])
        p += 12 + n
    return header, shaders


def read_xpso(path):
    d = open(path, "rb").read()
    recs = [d[p:p + PIPELINE_RECORD] for p in range(12, len(d) - PIPELINE_RECORD + 1, PIPELINE_RECORD)]
    return d[:12], recs


def vfetch_dwords(U):
    """Indices of the dwords of vertex fetch instructions, found through the control flow."""
    n, res, k, first = len(U), set(), 0, len(U) // 3
    while k * 3 < min(n, first * 3):
        d0, d1, d2 = U[3 * k:3 * k + 3]
        for ins in (d0 | (d1 & 0xFFFF) << 32, (d1 >> 16) | d2 << 16):
            if (ins >> 44) & 0xF in (1, 2, 3, 4, 5, 6, 13, 14):  # exec kinds
                addr, cnt, seq = ins & 0xFFF, (ins >> 12) & 7, (ins >> 16) & 0xFFF
                if addr:
                    first = min(first, addr)
                for j in range(cnt):
                    a = addr + j
                    if (seq >> (2 * j)) & 1 and 3 * a + 2 < n and (U[3 * a] & 0x1F) == 0:
                        res |= {3 * a, 3 * a + 1, 3 * a + 2}
        k += 1
    return res


def be(b):
    return struct.unpack(">%dI" % (len(b) // 4), b)


def locate(src, ucode):
    """Offset of the shader in src and its fetch fixups [(dword, xor)], or None."""
    p = src.find(ucode)
    if p >= 0:
        return p, []
    U = be(ucode)
    vf = vfetch_dwords(U)
    if not vf:
        return None
    head = ucode[:24]
    p = src.find(head)
    while p >= 0:
        if p + len(ucode) <= len(src):
            D = be(src[p:p + len(ucode)])
            if all(D[k] == U[k] for k in range(len(U)) if k not in vf):
                return p, [(k, D[k] ^ U[k]) for k in sorted(vf) if D[k] != U[k]]
        p = src.find(head, p + 1)
    return None


def main():
    if len(sys.argv) < 5:
        raise SystemExit(__doc__)
    iso, image_path, out = sys.argv[1], sys.argv[2], sys.argv[3]
    xsh_header = xpso_header = None
    shaders, pipelines = {}, {}
    for d in sys.argv[4:]:
        h, s = read_xsh(os.path.join(d, TITLE + ".xsh"))
        ph, p = read_xpso(os.path.join(d, TITLE + ".fbo.vk.xpso"))
        if xsh_header not in (None, h) or xpso_header not in (None, ph):
            raise SystemExit(f"{d}: storage from another SDK version")
        xsh_header, xpso_header = h, ph
        shaders.update(s)
        for r in p:
            pipelines.setdefault(r[:8], r)

    f, base, rs, rz = xiso.open_image(iso)
    for path, start, length, is_dir in xiso.walk_tree(f, base, rs, rz):
        if path.lower() == SOURCE:
            f.seek(base + start * xiso.SECTOR)
            src = zlib.decompressobj().decompress(f.read(length)[SOURCE_SKIP:])
            break
    else:
        raise SystemExit(f"{SOURCE} is not on the disc")

    image = open(image_path, "rb").read()
    sources = [(SOURCE_DISC, SOURCE, SOURCE_SKIP, len(src), zlib.crc32(src), src),
               # The image is checked shader by shader only: its padding may differ by tool.
               (SOURCE_IMAGE, "default.xex", 0, len(image), 0, image)]
    found = {}
    for h, (bits, ucode) in sorted(shaders.items()):
        for index, (_, _, _, _, _, data) in enumerate(sources):
            loc = locate(data, ucode)
            if loc is None:
                continue
            p, fix = loc
            rebuilt = bytearray(data[p:p + len(ucode)])
            for k, x in fix:
                v = struct.unpack_from(">I", rebuilt, 4 * k)[0] ^ x
                struct.pack_into(">I", rebuilt, 4 * k, v)
            assert bytes(rebuilt) == ucode, hex(h)
            found[h] = (bits, index, p, fix, zlib.crc32(ucode))
            break

    kept = []
    for r in pipelines.values():
        vs, _, ps, _ = struct.unpack_from("<QQQQ", r, 8)
        if vs in found and (ps == 0 or ps in found):
            kept.append(r)

    blob = bytearray(b"KFSR" + struct.pack("<I", RECIPE_VERSION) + xsh_header + xpso_header)
    blob += struct.pack("<H", len(sources))
    for kind, name, skip, size, crc, _ in sources:
        name = name.encode()
        blob += struct.pack("<BH", kind, len(name)) + name + struct.pack("<III", skip, size, crc)
    blob += struct.pack("<I", len(found))
    for h, (bits, index, p, fix, crc) in sorted(found.items()):
        blob += struct.pack("<QIBIIH", h, bits, index, p, crc, len(fix))
        for k, x in fix:
            blob += struct.pack("<HI", k, x)
    blob += struct.pack("<I", len(kept))
    for r in sorted(kept):
        blob += r
    open(out, "wb").write(blob)
    per = [sum(1 for v in found.values() if v[1] == i) for i in range(len(sources))]
    print(f"{len(found)} of {len(shaders)} shaders ({per[0]} disc, {per[1]} image), {len(kept)} of {len(pipelines)} pipelines, "
          f"{len(blob)} bytes -> {out}")


if __name__ == "__main__":
    main()
