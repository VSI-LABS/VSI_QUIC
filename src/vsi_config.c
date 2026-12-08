#include "vsi_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void cc_config_defaults(CcConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->profile_name, sizeof(cfg->profile_name), "default");
    cfg->algo = CC_BBR;
    cfg->max_window = 512;
    cfg->ack_every_n = 16;
    cfg->initial_cwnd = 20;
    cfg->rto_min_ms = 20;
    cfg->rto_max_ms = 1000;
    cfg->socket_buf_kb = 1024;
    cfg->pacing_enabled = true;
}

static const char *skip_ws(const char *p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

static const char *find_json_key(const char *start, const char *end, const char *key) {
    char pattern[128];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    size_t plen = strlen(pattern);

    const char *p = start;
    bool in_str = false;
    int depth = 0;

    while (p < end) {
        if (*p == '"' && (p == start || p[-1] != '\\')) {
            if (!in_str && depth == 0 && (size_t)(end - p) >= plen &&
                strncmp(p, pattern, plen) == 0) {
                const char *after = skip_ws(p + plen);
                if (after < end && *after == ':') {
                    return skip_ws(after + 1);
                }
            }
            in_str = !in_str;
        } else if (!in_str) {
            if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                depth--;
            }
        }
        p++;
    }
    return NULL;
}

static int parse_json_string(const char *val, const char *end, char *out, size_t out_cap) {
    if (val == NULL || val >= end || *val != '"') {
        return -1;
    }
    val++;
    size_t i = 0;
    while (val < end && *val != '"') {
        if (*val == '\\' && (val + 1) < end) {
            val++;
        }
        if (i + 1 < out_cap) {
            out[i++] = *val;
        }
        val++;
    }
    if (val >= end || *val != '"') {
        return -1;
    }
    out[i] = '\0';
    return 0;
}

static int parse_json_u32(const char *val, const char *end, uint32_t *out) {
    if (val == NULL || val >= end || !isdigit((unsigned char)*val)) {
        return -1;
    }
    char *num_end = NULL;
    unsigned long v = strtoul(val, &num_end, 10);
    if (num_end == val || num_end > end) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static int parse_json_bool(const char *val, const char *end, bool *out) {
    if (val == NULL || val >= end) {
        return -1;
    }
    if ((size_t)(end - val) >= 4 && strncmp(val, "true", 4) == 0) {
        *out = true;
        return 0;
    }
    if ((size_t)(end - val) >= 5 && strncmp(val, "false", 5) == 0) {
        *out = false;
        return 0;
    }
    return -1;
}

static int find_matching_brace(const char *open_brace, const char *limit, const char **close_out) {
    if (open_brace == NULL || open_brace >= limit || *open_brace != '{') {
        return -1;
    }
    int depth = 0;
    bool in_str = false;
    const char *p = open_brace;
    while (p < limit) {
        if (*p == '"' && (p == open_brace || p[-1] != '\\')) {
            in_str = !in_str;
        } else if (!in_str) {
            if (*p == '{') {
                depth++;
            } else if (*p == '}') {
                depth--;
                if (depth == 0) {
                    *close_out = p;
                    return 0;
                }
            }
        }
        p++;
    }
    return -1;
}

static char *read_json_file(const char *path, long *size_out) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        perror("fopen config failed");
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long fsz = ftell(fp);
    if (fsz <= 0 || fsz > 1024 * 1024) {
        fprintf(stderr, "Invalid config file size: %s\n", path);
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    char *buf = malloc((size_t)fsz + 1);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[fsz] = '\0';
    fclose(fp);
    *size_out = fsz;
    return buf;
}

int cc_config_load(const char *path, const char *profile_override, CcConfig *cfg) {
    if (path == NULL || cfg == NULL) {
        return -1;
    }

    long fsz = 0;
    char *buf = read_json_file(path, &fsz);
    if (buf == NULL) {
        return -1;
    }

    const char *root_open = skip_ws(buf);
    const char *root_close = NULL;
    if (find_matching_brace(root_open, buf + fsz, &root_close) < 0) {
        fprintf(stderr, "Malformed JSON root in %s\n", path);
        free(buf);
        return -1;
    }

    cc_config_defaults(cfg);

    char target_profile[64] = {0};
    if (profile_override != NULL && profile_override[0] != '\0') {
        snprintf(target_profile, sizeof(target_profile), "%s", profile_override);
    } else {
        const char *ap = find_json_key(root_open + 1, root_close, "active_profile");
        if (parse_json_string(ap, root_close, target_profile, sizeof(target_profile)) < 0) {
            fprintf(stderr, "Missing 'active_profile' in %s\n", path);
            free(buf);
            return -1;
        }
    }
    snprintf(cfg->profile_name, sizeof(cfg->profile_name), "%s", target_profile);

    const char *profs_val = find_json_key(root_open + 1, root_close, "profiles");
    const char *profs_close = NULL;
    if (find_matching_brace(profs_val, root_close, &profs_close) < 0) {
        fprintf(stderr, "Missing 'profiles' object in %s\n", path);
        free(buf);
        return -1;
    }

    const char *prof_val = find_json_key(profs_val + 1, profs_close, target_profile);
    const char *prof_close = NULL;
    if (find_matching_brace(prof_val, profs_close, &prof_close) < 0) {
        fprintf(stderr, "Profile '%s' not found in %s\n", target_profile, path);
        free(buf);
        return -1;
    }

    const char *p_start = prof_val + 1;
    const char *val = NULL;

    char algo_str[32] = {0};
    if ((val = find_json_key(p_start, prof_close, "algo")) != NULL) {
        if (parse_json_string(val, prof_close, algo_str, sizeof(algo_str)) < 0 ||
            cc_parse_algo(algo_str, &cfg->algo) < 0) {
            fprintf(stderr, "Invalid 'algo' in profile '%s'\n", target_profile);
            free(buf);
            return -1;
        }
    }

    if ((val = find_json_key(p_start, prof_close, "max_window")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->max_window) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "ack_every_n")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->ack_every_n) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "initial_cwnd")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->initial_cwnd) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "rto_min_ms")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->rto_min_ms) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "rto_max_ms")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->rto_max_ms) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "socket_buf_kb")) != NULL) {
        if (parse_json_u32(val, prof_close, &cfg->socket_buf_kb) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(p_start, prof_close, "pacing_enabled")) != NULL) {
        if (parse_json_bool(val, prof_close, &cfg->pacing_enabled) < 0) {
            free(buf);
            return -1;
        }
    }

    free(buf);

    if (cfg->max_window < 16 || cfg->max_window > 4096 ||
        cfg->ack_every_n < 1 || cfg->ack_every_n > cfg->max_window ||
        cfg->initial_cwnd < 4 || cfg->initial_cwnd > cfg->max_window ||
        cfg->rto_min_ms < 5 || cfg->rto_min_ms > 5000 ||
        cfg->rto_max_ms < cfg->rto_min_ms || cfg->rto_max_ms > 10000 ||
        cfg->socket_buf_kb < 64 || cfg->socket_buf_kb > 16384) {
        fprintf(stderr, "Config values out of valid range in profile '%s'\n", target_profile);
        return -1;
    }

    return 0;
}

int vsi_parse_role(const char *str, VsiRole *out) {
    if (str == NULL || out == NULL) {
        return -1;
    }
    if (strcmp(str, "receiver") == 0) {
        *out = VSI_ROLE_RECEIVER;
        return 0;
    }
    if (strcmp(str, "sender") == 0) {
        *out = VSI_ROLE_SENDER;
        return 0;
    }
    return -1;
}

const char *vsi_role_name(VsiRole role) {
    return (role == VSI_ROLE_SENDER) ? "sender" : "receiver";
}

void vsi_app_config_defaults(VsiAppConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->role = VSI_ROLE_RECEIVER;
    snprintf(cfg->bind_ip, sizeof(cfg->bind_ip), "0.0.0.0");
    snprintf(cfg->remote_ip, sizeof(cfg->remote_ip), "127.0.0.1");
    cfg->port = 8086;
    snprintf(cfg->cc_config_path, sizeof(cfg->cc_config_path), "cc_config.json");
    cfg->profile[0] = '\0';
    cfg->input_file[0] = '\0';
    cfg->multi_session = true;
    snprintf(cfg->output_dir, sizeof(cfg->output_dir), "session_exp_out");
    snprintf(cfg->output_file, sizeof(cfg->output_file), "exp_out.bin");
}

int vsi_app_config_load(const char *path, VsiAppConfig *cfg) {
    if (path == NULL || cfg == NULL) {
        return -1;
    }

    long fsz = 0;
    char *buf = read_json_file(path, &fsz);
    if (buf == NULL) {
        return -1;
    }

    const char *root_open = skip_ws(buf);
    const char *root_close = NULL;
    if (find_matching_brace(root_open, buf + fsz, &root_close) < 0) {
        fprintf(stderr, "Malformed JSON root in %s\n", path);
        free(buf);
        return -1;
    }

    vsi_app_config_defaults(cfg);

    const char *r_start = root_open + 1;
    const char *val = NULL;

    char role_str[32] = {0};
    if ((val = find_json_key(r_start, root_close, "role")) != NULL) {
        if (parse_json_string(val, root_close, role_str, sizeof(role_str)) < 0 ||
            vsi_parse_role(role_str, &cfg->role) < 0) {
            fprintf(stderr, "Invalid 'role' in %s (use 'receiver' or 'sender')\n", path);
            free(buf);
            return -1;
        }
    }

    if ((val = find_json_key(r_start, root_close, "bind_ip")) != NULL) {
        if (parse_json_string(val, root_close, cfg->bind_ip, sizeof(cfg->bind_ip)) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(r_start, root_close, "remote_ip")) != NULL) {
        if (parse_json_string(val, root_close, cfg->remote_ip, sizeof(cfg->remote_ip)) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(r_start, root_close, "port")) != NULL) {
        uint32_t port_u32 = 0;
        if (parse_json_u32(val, root_close, &port_u32) < 0 || port_u32 == 0 || port_u32 > 65535) {
            fprintf(stderr, "Invalid 'port' in %s\n", path);
            free(buf);
            return -1;
        }
        cfg->port = (uint16_t)port_u32;
    }
    if ((val = find_json_key(r_start, root_close, "cc_config")) != NULL) {
        if (parse_json_string(val, root_close, cfg->cc_config_path, sizeof(cfg->cc_config_path)) < 0) {
            free(buf);
            return -1;
        }
    }
    if ((val = find_json_key(r_start, root_close, "profile")) != NULL) {
        if (parse_json_string(val, root_close, cfg->profile, sizeof(cfg->profile)) < 0) {
            free(buf);
            return -1;
        }
    }

    const char *snd_val = find_json_key(r_start, root_close, "sender");
    if (snd_val != NULL) {
        const char *snd_close = NULL;
        if (find_matching_brace(snd_val, root_close, &snd_close) < 0) {
            fprintf(stderr, "Malformed 'sender' object in %s\n", path);
            free(buf);
            return -1;
        }
        if ((val = find_json_key(snd_val + 1, snd_close, "input_file")) != NULL) {
            if (parse_json_string(val, snd_close, cfg->input_file, sizeof(cfg->input_file)) < 0) {
                free(buf);
                return -1;
            }
        }
    }

    const char *rcv_val = find_json_key(r_start, root_close, "receiver");
    if (rcv_val != NULL) {
        const char *rcv_close = NULL;
        if (find_matching_brace(rcv_val, root_close, &rcv_close) < 0) {
            fprintf(stderr, "Malformed 'receiver' object in %s\n", path);
            free(buf);
            return -1;
        }
        if ((val = find_json_key(rcv_val + 1, rcv_close, "multi_session")) != NULL) {
            if (parse_json_bool(val, rcv_close, &cfg->multi_session) < 0) {
                free(buf);
                return -1;
            }
        }
        if ((val = find_json_key(rcv_val + 1, rcv_close, "output_dir")) != NULL) {
            if (parse_json_string(val, rcv_close, cfg->output_dir, sizeof(cfg->output_dir)) < 0) {
                free(buf);
                return -1;
            }
        }
        if ((val = find_json_key(rcv_val + 1, rcv_close, "output_file")) != NULL) {
            if (parse_json_string(val, rcv_close, cfg->output_file, sizeof(cfg->output_file)) < 0) {
                free(buf);
                return -1;
            }
        }
    }

    free(buf);
    return 0;
}
