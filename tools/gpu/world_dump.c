// world_dump — пачка мира из частей (r3d_world_parts) в дамп OVGD для
// ovdecode: небо, непрозрачное, вырезы, полупрозрачное, рука — как кадр игры
#include <stdio.h>
#include <stdint.h>
#include "../../src/drivers/igpu_3d.h"

int main(int argc, char** argv) {
    static uint32_t bb[R3D_WSIZE / 4];
    static r3d_wvert_t v[30];
    for (int i = 0; i < 30; i++) {
        v[i].x = (float)(100 + (i % 7) * 50); v[i].y = (float)(100 + (i % 3) * 60); v[i].z = 0.5f; v[i].w = 1;
        v[i].uw = 0.5f; v[i].vw = 0.25f; v[i].iw = 0.5f; v[i].shade = 1; v[i].layer = 2; v[i].fogw = 0.15f;
        v[i].zk = 1; v[i].zb = 0; v[i].sr = 0.5f; v[i].sg = 0.7f; v[i].sb = 1.0f; v[i].pad = 0;
    }
    const r3d_part_t parts[6] = { { 0, 2, R3D_ZCLEAR, 0 }, { 2, 3, R3D_OPAQUE, 0 }, { 5, 2, R3D_CUTOUT, 0 },
                                  { 0, 2, R3D_SKYLAST, 0 }, { 7, 1, R3D_BLEND, 0 }, { 8, 2, R3D_OPAQUE, 0 } };
    const uint32_t bb_gtt = 0x7FE00000u, vb = 0x70000000u;
    uint32_t len = r3d_world_parts(bb, bb_gtt, 0, 6400, 1600, 900, 0x7FD00000u, 64, 64, 40,
                                   0x7F000000u, 6400, vb, 10, 0x7E000000u, 6400, parts, 6, 204);
    fprintf(stderr, "частей 6, команд %u байт\n", len);
    if (!len) return 1;
    FILE* f = fopen(argc > 1 ? argv[1] : "world.ovgd", "wb");
    uint32_t pci = 0x0A16, kind = 1, size = R3D_WSIZE;
    uint64_t addr = bb_gtt;
    fwrite("OVGD", 1, 4, f); fwrite(&pci, 4, 1, f);
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(bb, 1, size, f);
    kind = 0; size = sizeof v; addr = vb;
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(v, 1, size, f);
    fclose(f);
    return 0;
}
