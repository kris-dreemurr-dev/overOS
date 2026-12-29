// blt_dump — те же команды BLT, что отдаёт ядро (igpu_cmd.h), в дамп OVGD:
// проверка формата декодером Mesa (ovdecode) без ноутбука.
#include <stdio.h>
#include <stdint.h>
#include "../../src/drivers/igpu_cmd.h"

static void rec(FILE* f, uint32_t kind, uint64_t addr, const void* d, uint32_t size) {
    fwrite(&kind, 4, 1, f); fwrite(&size, 4, 1, f); fwrite(&addr, 8, 1, f); fwrite(d, 1, size, f);
}

int main(int argc, char** argv) {
    uint32_t ring[256], n = 0;
    // как gpu screen: три полосы, копия, номер
    n += cmd_color_blt(ring + n, 0, 6400, 1340, 20, 240, 40, 0xFFE04040u);
    n += cmd_color_blt(ring + n, 0, 6400, 1340, 60, 240, 40, 0xFF40C040u);
    n += cmd_src_copy(ring + n, 0, 6400, 1340, 150, 0, 6400, 1340, 20, 240, 120);
    n += cmd_bcs_seqno(ring + n, 1);
    FILE* f = fopen(argc > 1 ? argv[1] : "blt.ovgd", "wb");
    uint32_t pci = 0x0A16;
    fwrite("OVGD", 1, 4, f); fwrite(&pci, 4, 1, f);
    rec(f, 3, 0x7FEF0000u, ring, n * 4);
    fclose(f);
    return 0;
}
