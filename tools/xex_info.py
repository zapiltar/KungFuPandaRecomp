#!/usr/bin/env python3
"""Print the header of an Xbox 360 XEX2 executable (no decryption needed).

    python tools/xex_info.py <default.xex>

Shows module flags, title/media IDs, versions, entry point, image base,
encryption/compression type and the import libraries the recomp runtime
will have to provide. Read-only.
"""
import struct
import sys

KEYS = {
    0x000002FF: "resource_info", 0x000003FF: "file_format_info",
    0x00000405: "delta_patch_descriptor", 0x000080FF: "bounding_path",
    0x00010001: "original_base_address", 0x00010100: "entry_point",
    0x00010201: "image_base_address", 0x000103FF: "import_libraries",
    0x00018002: "checksum_timestamp", 0x00018102: "enabled_for_callcap",
    0x00018200: "enabled_for_fastcap", 0x000183FF: "original_pe_name",
    0x000200FF: "static_libraries", 0x00020104: "tls_info",
    0x00020200: "default_stack_size", 0x00020301: "default_fs_cache_size",
    0x00020401: "default_heap_size", 0x00028002: "page_heap_size_flags",
    0x00030000: "system_flags", 0x00040006: "execution_info",
    0x00040201: "title_workspace_size", 0x00040310: "game_ratings",
    0x00040404: "lan_key", 0x000405FF: "xbox360_logo",
    0x000406FF: "multidisc_media_ids", 0x000407FF: "alternate_title_ids",
    0x00040801: "additional_title_memory", 0x00E10402: "exports_by_name",
}
ENC = {0: "none", 1: "normal (AES)"}
COMP = {0: "none", 1: "basic", 2: "normal (LZX)", 3: "delta"}


def ver(v):
    return f"{v >> 28}.{(v >> 24) & 0xF}.{(v >> 8) & 0xFFFF}.{v & 0xFF}"


def main(path):
    d = open(path, "rb").read()
    if d[:4] != b"XEX2":
        raise SystemExit(f"not XEX2 (magic {d[:4]!r})")
    mflags, pe_off, _, sec_off, nhdr = struct.unpack_from(">IIIII", d, 4)
    print(f"file            {path} ({len(d):,} bytes)")
    print(f"module_flags    0x{mflags:08X}")
    print(f"pe_data_offset  0x{pe_off:X}")
    load_addr = struct.unpack_from(">I", d, sec_off + 0x110)[0]
    img_size = struct.unpack_from(">I", d, sec_off + 4)[0]
    print(f"load_address    0x{load_addr:08X}  image_size 0x{img_size:X}")
    for i in range(nhdr):
        key, val = struct.unpack_from(">II", d, 24 + i * 8)
        name = KEYS.get(key, f"0x{key:08X}")
        if key == 0x00040006:  # execution info
            media, version, base_ver, title, plat, ex_type, disc, discs = struct.unpack_from(">IIIIBBBB", d, val)
            print(f"execution_info  title_id {title:08X}  media_id {media:08X}  version {ver(version)}"
                  f"  base {ver(base_ver)}  disc {disc}/{discs}")
        elif key == 0x000003FF:
            enc, comp = struct.unpack_from(">HH", d, val + 4)
            print(f"file_format     encryption {ENC.get(enc, enc)}  compression {COMP.get(comp, comp)}")
        elif key == 0x000103FF:
            size, _, nstr = struct.unpack_from(">III", d, val)
            p = val + 12
            names = []
            end = p + struct.unpack_from(">I", d, val + 4)[0]
            while len(names) < nstr and p < end:
                s = d[p:d.index(b"\0", p)].decode()
                names.append(s)
                p += (len(s) + 4) & ~3
            print(f"import_libs     {', '.join(names)}")
        elif key == 0x000183FF:
            n = struct.unpack_from(">I", d, val)[0]
            print(f"original_pe     {d[val + 4: val + n].split(b'\0')[0].decode()}")
        elif key & 0xFF == 0x00 or key & 0xFF == 0x01:
            print(f"{name:<15} 0x{val:08X}")
        else:
            print(f"{name:<15} @0x{val:X}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    main(sys.argv[1])
