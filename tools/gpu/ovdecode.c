/* ovdecode — разбор команд GPU Intel из дампа overOS декодером Mesa.
 *
 * Ядро overOS (src/drivers/igpu.c) и стенд на ПК (tools/gpu) пишут, что они
 * отдали видеокарте: куски памяти GGTT и где начинается пачка команд. Здесь
 * это загружается и печатается тем же декодером, что у aubinator, — с именами
 * команд и полей из XML-описаний Intel (gen75 = Haswell). Так формат каждой
 * команды проверяется на ПК, до запуска на ноутбуке.
 *
 * Формат дампа (всё little-endian):
 *   "OVGD" u32 pci_id
 *   записи: u32 kind, u32 size, u64 addr, данные
 *   kind: 0 — память, 1 — пачка 3D, 2 — кольцо 3D, 3 — кольцо BLT, 4 — пачка BLT
 *
 * Собирается внутри дерева Mesa (tools/build_mesa_tools.sh добавляет его в
 * src/intel/tools/meson.build).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <getopt.h>

#include "intel_tools.h"
#include "dev/intel_device_info.h"

struct chunk { uint32_t kind, size; uint64_t addr; uint8_t* data; };
static struct chunk s_ch[4096];
static int s_n;

static struct intel_batch_decode_bo get_bo(void* user, bool ppgtt, uint64_t addr) {
    (void)user; (void)ppgtt;
    struct intel_batch_decode_bo bo = { 0 };
    for (int i = 0; i < s_n; i++)
        if (addr >= s_ch[i].addr && addr < s_ch[i].addr + s_ch[i].size) {
            bo.addr = s_ch[i].addr;
            bo.size = s_ch[i].size;
            bo.map = s_ch[i].data;
            return bo;
        }
    return bo;
}

int main(int argc, char** argv) {
    int color = 0, opt;
    while ((opt = getopt(argc, argv, "c")) != -1) if (opt == 'c') color = 1;
    if (optind >= argc) { fprintf(stderr, "usage: ovdecode [-c] dump.ovgd\n"); return 2; }
    FILE* f = fopen(argv[optind], "rb");
    if (!f) { perror(argv[optind]); return 1; }
    char magic[4];
    uint32_t pci_id;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "OVGD", 4) || fread(&pci_id, 4, 1, f) != 1) {
        fprintf(stderr, "не дамп OVGD\n"); return 1;
    }
    for (;;) {
        struct chunk c;
        if (fread(&c.kind, 4, 1, f) != 1) break;
        if (fread(&c.size, 4, 1, f) != 1 || fread(&c.addr, 8, 1, f) != 1) break;
        c.data = malloc(c.size ? c.size : 1);
        if (fread(c.data, 1, c.size, f) != c.size) { fprintf(stderr, "дамп обрезан\n"); return 1; }
        if (s_n < 4096) s_ch[s_n++] = c;
    }
    fclose(f);

    struct intel_device_info devinfo;
    if (!intel_get_device_info_from_pci_id((int)pci_id, &devinfo)) {
        fprintf(stderr, "неизвестный pci id 0x%x\n", pci_id); return 1;
    }
    struct intel_isa_info isa;
    struct intel_batch_decode_ctx ctx;
    enum intel_batch_decode_flags fl = INTEL_BATCH_DECODE_FULL | INTEL_BATCH_DECODE_OFFSETS |
                                       INTEL_BATCH_DECODE_FLOATS | INTEL_BATCH_DECODE_SURFACES |
                                       INTEL_BATCH_DECODE_SAMPLERS | INTEL_BATCH_DECODE_VB_DATA;
    if (color) fl |= INTEL_BATCH_DECODE_IN_COLOR;
    intel_decoder_init(&ctx, &isa, &devinfo, stdout, fl, NULL, get_bo, NULL, NULL);
    if (!ctx.spec) { fprintf(stderr, "нет XML-описания для этого GPU\n"); return 1; }
    printf("GPU: %s (pci 0x%04x, ver %d)\n", devinfo.name, pci_id, devinfo.verx10);
    for (int i = 0; i < s_n; i++) {
        if (s_ch[i].kind == 0) continue;
        uint32_t k = s_ch[i].kind;
        ctx.engine = k >= 3 ? INTEL_ENGINE_CLASS_COPY : INTEL_ENGINE_CLASS_RENDER;
        printf("\n==== %s %s @ 0x%08llx, %u байт ====\n", (k == 2 || k == 3) ? "кольцо" : "пачка",
               k >= 3 ? "BLT" : "3D",
               (unsigned long long)s_ch[i].addr, s_ch[i].size);
        intel_print_batch(&ctx, (const uint32_t*)s_ch[i].data, s_ch[i].size, s_ch[i].addr, k == 2 || k == 3);
    }
    intel_batch_decode_ctx_finish(&ctx);
    return 0;
}
