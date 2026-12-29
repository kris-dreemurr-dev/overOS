// r3d_dump — пачка 3D-конвейера из igpu_3d.h в дамп OVGD, чтобы декодер Mesa
// (ovdecode) проверил каждую команду, поле и шейдер до запуска на ноутбуке.
#include <stdio.h>
#include <stdint.h>
#include "../../src/drivers/igpu_3d.h"
#include "../../src/drivers/igpu_cmd.h"

int main(int argc, char** argv) {
    static uint32_t bb[R3D_SIZE / 4];
    const uint32_t bb_gtt = 0x7FE00000u;                 // как в ядре: конец окна GTT
    const r3d_vert_t v[] = {
        { 1000, 600, 0, 1,  1, 0.5f, 0, 1 }, { 600, 600, 0, 1,  1, 0.5f, 0, 1 }, { 600, 300, 0, 1,  1, 0.5f, 0, 1 },
        { 1040, 600, 0, 1,  1, 0, 0, 1 },    { 1340, 600, 0, 1,  0, 1, 0, 1 },    { 1190, 300, 0, 1,  0, 0, 1, 1 },
    };
    uint32_t len = r3d_batch(bb, bb_gtt, 0, 6400, 1600, 900, v, 3, 1);
    FILE* f = fopen(argc > 1 ? argv[1] : "r3d.ovgd", "wb");
    uint32_t pci = 0x0A16, kind = 1, size = R3D_SIZE;
    uint64_t addr = bb_gtt;
    fwrite("OVGD", 1, 4, f); fwrite(&pci, 4, 1, f);
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(bb, 1, size, f);
    // кольцо 3D, как его заполняет run_3d в ядре
    uint32_t ring[32], n = 0;
    n += cmd_rcs_invalidate(ring + n, 0x7FEF5300u);
    n += cmd_rcs_timestamp(ring + n, 0x7FEF5400u);
    n += cmd_batch_start(ring + n, bb_gtt);
    n += cmd_rcs_seqno(ring + n, 2, 0x7FEF5408u);
    kind = 2; size = n * 4; addr = 0x7FEF4000u;
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(ring, 1, size, f);
    fclose(f);
    fprintf(stderr, "команд: %u байт\n", len);
    return 0;
}
