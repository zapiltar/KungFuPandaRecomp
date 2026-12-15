o1heap v2 (MIT, Pavel Kirienko), the copy vendored by UnleashedRecomp:
its CLZ uses __builtin_clzll (64-bit safe on Windows) and heap.cpp relies on its v2 fragment header.
