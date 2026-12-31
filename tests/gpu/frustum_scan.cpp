#include <windows.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "hooks/frustum_dirs.h"
#include "hooks/ground_shader.h"
int main() { FILE* F = fopen("fs.txt", "w"); setvbuf(F, 0, _IONBF, 0); std::vector<uint8_t> o; for (const char* fn : {"mr.bin", "pc/hdr.bin", "pc/dof.bin", "pc/lightshafts.bin", "pc/radial_blur.bin", "pc/base.bin", "pc/ui.bin", "pc/fill.bin", "pc/ffp.bin", "pc/edge_aa.bin"}) { FILE* m = fopen(fn, "rb"); if (!m) continue; _fseeki64(m, 0, SEEK_END); size_t k = (size_t)_ftelli64(m), at = o.size(); rewind(m); o.resize(at + k); fread(o.data() + at, 1, k, m); fclose(m); }
    long all = 0, hit = 0; size_t n = o.size(); for (size_t p = 0; p + 32 < n;) { uint8_t* q = (uint8_t*)memchr(o.data() + p, 'D', n - 32 - p); if (!q) break; p = q - o.data(); uint32_t l; memcpy(&l, q + 24, 4); if (memcmp(q, "DXBC", 4) || l < 64 || p + l > n) { ++p; continue; } std::vector<uint8_t> x; if (hooks::frustum_patch(q, l, x)) { ++hit; uint32_t s[4]; hooks::dxbc_checksum(x.data(), x.size(), s); fprintf(F, "%ld: %u -> %zu bytes, checksum %s\n", all, l, x.size(), memcmp(s, &x[4], 16) ? "WRONG" : "ok"); char nm[32]; sprintf(nm, "pf/x%ld.cso", all); FILE* w = fopen(nm, "wb"); fwrite(x.data(), 1, x.size(), w); fclose(w); } ++all; p += l; }
    fprintf(F, "%ld shaders, %ld rewritten\nDONE\n", all, hit); fclose(F); return 0; }
