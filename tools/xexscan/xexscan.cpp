// xexscan: load a retail XEX with XenonUtils (decrypt + decompress) and
//   - list sections
//   - find the PPC register save/restore helpers XenonRecomp needs
//   - optionally write the decrypted image to disk (never commit it)
//
//   xexscan <default.xex> [--dump <out.bin>]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>
#include <image.h>
#include <file.h>

struct Pattern { const char* key; std::vector<uint8_t> bytes; };

static const Pattern kPatterns[] = {
    {"restgprlr_14_address", {0xe9, 0xc1, 0xff, 0x68}},
    {"savegprlr_14_address", {0xf9, 0xc1, 0xff, 0x68}},
    {"restfpr_14_address",   {0xc9, 0xcc, 0xff, 0x70}},
    {"savefpr_14_address",   {0xd9, 0xcc, 0xff, 0x70}},
    {"restvmx_14_address",   {0x39, 0x60, 0xfe, 0xe0, 0x7d, 0xcb, 0x60, 0xce}},
    {"savevmx_14_address",   {0x39, 0x60, 0xfe, 0xe0, 0x7d, 0xcb, 0x61, 0xce}},
    {"restvmx_64_address",   {0x39, 0x60, 0xfc, 0x00, 0x10, 0x0b, 0x60, 0xcb}},
    {"savevmx_64_address",   {0x39, 0x60, 0xfc, 0x00, 0x10, 0x0b, 0x61, 0xcb}},
};

int main(int argc, char** argv)
{
    if (argc < 2) { std::fprintf(stderr, "usage: xexscan <xex> [--dump out.bin]\n"); return 1; }
    auto file = LoadFile(argv[1]);
    if (file.empty()) { std::fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }
    Image image = Image::ParseImage(file.data(), file.size());
    if (!image.data) { std::fprintf(stderr, "XenonUtils could not parse the XEX\n"); return 1; }

    std::printf("# base 0x%zX size 0x%X entry 0x%zX\n", image.base, image.size, image.entry_point);
    for (auto& s : image.sections)
        std::printf("# section %-8s 0x%08zX..0x%08zX %s\n", s.name.c_str(), s.base, s.base + s.size,
                    (s.flags & SectionFlags_Code) ? "code" : "data");

    for (auto& p : kPatterns)
    {
        std::vector<size_t> hits;
        for (auto& s : image.sections)
        {
            if (!(s.flags & SectionFlags_Code)) continue;
            for (uint32_t i = 0; i + p.bytes.size() <= s.size; i += 4)
                if (std::memcmp(s.data + i, p.bytes.data(), p.bytes.size()) == 0)
                    hits.push_back(s.base + i);
        }
        if (hits.size() == 1)
            std::printf("%s = 0x%zX\n", p.key, hits[0]);
        else
        {
            std::printf("# %s: %zu matches", p.key, hits.size());
            for (size_t i = 0; i < hits.size() && i < 8; i++) std::printf(" 0x%zX", hits[i]);
            std::printf("\n");
        }
    }

    for (int i = 2; i + 1 < argc; i++)
        if (std::strcmp(argv[i], "--dump") == 0)
        {
            std::ofstream out(argv[i + 1], std::ios::binary);
            out.write(reinterpret_cast<const char*>(image.data.get()), image.size);
            std::printf("# wrote decrypted image to %s (base 0x%zX)\n", argv[i + 1], image.base);
        }
    return 0;
}
