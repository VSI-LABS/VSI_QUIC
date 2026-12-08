#ifndef VSI_CONFIG_H
#define VSI_CONFIG_H

#include "vsi_cc.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    VSI_ROLE_RECEIVER = 0,
    VSI_ROLE_SENDER   = 1
} VsiRole;

typedef struct {
    VsiRole  role;
    char     bind_ip[64];
    char     remote_ip[64];
    uint16_t port;
    char     cc_config_path[256];
    char     profile[64];
    char     input_file[512];
    bool     multi_session;
    char     output_dir[512];
    char     output_file[512];
} VsiAppConfig;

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

void        cc_config_defaults(CcConfig *cfg);
int         cc_config_load(const char *path, const char *profile_override, CcConfig *cfg);

int         vsi_parse_role(const char *str, VsiRole *out);
const char *vsi_role_name(VsiRole role);
void        vsi_app_config_defaults(VsiAppConfig *cfg);
int         vsi_app_config_load(const char *path, VsiAppConfig *cfg);

#endif // VSI_CONFIG_H
