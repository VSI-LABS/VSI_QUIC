#ifndef CONFIG_H
#define CONFIG_H

#include "cc.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char     profile_name[64];
    CcAlgo   algo;
    uint32_t max_window;
    uint32_t ack_every_n;
    uint32_t initial_cwnd;
    uint32_t rto_min_ms;
    uint32_t rto_max_ms;
    uint32_t socket_buf_kb;
    bool     pacing_enabled;
} CcConfig;

void cc_config_defaults(CcConfig *cfg);
int  cc_config_load(const char *path, const char *profile_override, CcConfig *cfg);

#endif // CONFIG_H
