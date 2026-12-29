#ifndef SYS_LOADER_H
#define SYS_LOADER_H

#include <stdint.h>

int  sys_load_module(const char* filename, const char* args);

// Менеджер драйверов (.drv / .sys)
void drvman_start(void);
int  drvman_load(const char* path);
int  drvman_unload(const char* name);
int  drvman_reload(const char* name_or_path);
int  drvman_handle_cmd(const char* cmd, char* out, int max);
int  drvman_get_net_info(void* out_buf);

#endif