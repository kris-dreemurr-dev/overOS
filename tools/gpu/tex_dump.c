// tex_dump — пачка «текстура + z-буфер» (r3d_tex_batch, сцена r3d_test_scene)
// в дамп OVGD для ovdecode
#include <stdio.h>
#include <stdint.h>
#include "../../src/drivers/igpu_3d.h"

int main(int argc, char** argv) {
    static uint32_t bb[R3D_SIZE / 4];
    r3d_tvert_t v[R3D_MAX_VERTS];
    int ntri = r3d_test_scene(v, 1600, 900);
    uint32_t len = r3d_tex_batch(bb, 0x7FE00000u, 0, 6400, 1600, 900, 0x7FD00000u, 16, 16,
                                 0x7F000000u, 6400, v, 0, ntri, argc > 2 ? R3D_LINEAR : 0);
    fprintf(stderr, "треугольников %d, команд %u байт\n", ntri, len);
    if (!len) return 1;
    FILE* f = fopen(argc > 1 ? argv[1] : "tex.ovgd", "wb");
    uint32_t pci = 0x0A16, kind = 1, size = R3D_SIZE;
    uint64_t addr = 0x7FE00000u;
    fwrite("OVGD", 1, 4, f); fwrite(&pci, 4, 1, f);
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(bb, 1, size, f);
    fclose(f);
    return 0;
}
