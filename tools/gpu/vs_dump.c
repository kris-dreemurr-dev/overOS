// vs_dump — пачка с вершинным шейдером (r3d_vs_batch) в дамп OVGD для
// ovdecode: небо, непрозрачное с отбраковкой, вырезы, полупрозрачное, очистка
// глубины — все режимы и переключения состояния, которые бывают в кадре
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "../../src/drivers/igpu_vs.h"

int main(int argc, char** argv) {
    static uint32_t bb[R3D_VSIZE / 4];
    static r3d_vsvert_t v[36];
    static float cs[3][32];
    for (int i = 0; i < 36; i++) {
        v[i].x = (float)(i % 3); v[i].y = (float)((i / 3) % 2); v[i].z = -3.0f; v[i].glow = 0;
        v[i].u = 0.25f; v[i].v = 0.5f; v[i].shade = 0.8f; v[i].layer = 1;
    }
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 32; i++) cs[k][i] = (float)(i % 5 == 0);
    const uint32_t bb_gtt = 0x7FE00000u, vb = 0x70000000u, cb = 0x71000000u;
    const r3d_vsdraw_t d[5] = {
        { vb, vb + sizeof v - 1, 0, 3, cb, R3D_SKY, 0 },
        { vb, vb + sizeof v - 1, 3, 12, cb + 128, R3D_OPAQUE, 1 },
        { vb, vb + sizeof v - 1, 15, 6, cb + 128, R3D_CUTOUT, 1 },
        { vb, vb + sizeof v - 1, 21, 6, cb + 256, R3D_BLEND, 0 },
        { vb, vb + sizeof v - 1, 27, 9, cb, R3D_ZCLEAR, 0 },
    };
    uint32_t start = r3d_vs_batch(bb, bb_gtt, 0, 6400, 1600, 900, 0x7FD00000u, 64, 64, 40,
                                  0x7F000000u, 6400, 0x7E000000u, 6400, d, 5, 2, 204, 280, 0, getenv("DIAG") ? atoi(getenv("DIAG")) : 0);
    fprintf(stderr, "вызовов 5, команды с 0x%08x\n", start);
    if (!start) return 1;
    FILE* f = fopen(argc > 1 ? argv[1] : "vs.ovgd", "wb");
    uint32_t pci = 0x0A16, kind = 0, size = R3D_VSIZE;
    uint64_t addr = bb_gtt;
    fwrite("OVGD", 1, 4, f); fwrite(&pci, 4, 1, f);
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(bb, 1, size, f);
    kind = 0; size = sizeof v; addr = vb;
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(v, 1, size, f);
    kind = 0; size = sizeof cs; addr = cb;
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(cs, 1, size, f);
    kind = 1; size = R3D_VSIZE - R3D_VSTATE; addr = start;
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(bb + R3D_VSTATE / 4, 1, size, f);
    fclose(f);
    return 0;
}
