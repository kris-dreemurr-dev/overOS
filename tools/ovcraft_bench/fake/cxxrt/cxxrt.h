// На основной машине new/delete берутся из libstdc++. Свободный кусок кучи
// движок спрашивает перед большими выделениями (буфер вершин GPU): здесь он
// «огромный»; замер памяти (memsim) подключает настоящий cxxrt — его сильная
// функция заменяет эту слабую
#include <stddef.h>
extern "C" size_t ov_heap_largest_free(void);
extern "C" __attribute__((weak)) size_t ov_heap_largest_free(void) { return (size_t)1 << 40; }
