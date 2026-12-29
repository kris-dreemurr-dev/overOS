// Подмена ovos.h для сборки тестов GPU на ПК (tools/gpu/vsref.c): печать,
// аргумент из GPUTEST_ARG, время, и ov_gpu_* — программная модель конвейера
#ifndef OVOS_HOST_H
#define OVOS_HOST_H
#include <stdint.h>
#include <stddef.h>
#include "../../../src/libs/common/ovgpu.h"
void ov_print(const char* s);
int ov_get_arg(char* buf, int max);
uint64_t ov_ms(void);
int ov_gpu_available(void);
int ov_gpu_draw(ov_gpu_draw_t* d);
int64_t ov_gpu_wait(uint32_t fence, uint32_t ms);
int ov_gpu_bo_create(ov_gpu_bo_t* b);
int ov_gpu_bo_destroy(uint32_t handle);
int ov_gpu_frame(ov_gpu_frame_t* f);
int ov_gpu_zread(ov_gpu_zread_t* z);
#endif
