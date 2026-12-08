#define _POSIX_C_SOURCE 200809L

#include "vsi_config.h"
#include "vsi_receiver.h"
#include "vsi_sender.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n\n"
           "Unified VSI-QUIC transport (role and endpoints configured via config.json).\n\n"
           "Options:\n"
           "  --config <path>       App config JSON (default: config.json)\n"
           "  --role <role>         Override role: sender | receiver\n"
           "  --bind-ip <ip>        Override receiver bind IP\n"
           "  --remote-ip <ip>      Override sender target IP\n"
           "  --port <port>         Override UDP port (1..65535)\n"
           "  --cc-config <path>    Override CC config JSON (default from config.json)\n"
           "  --profile <name>      Override CC profile (e.g., ethernet | wifi)\n"
           "  --input <file>        Override sender input file\n"
           "  --output-file <file>  Override receiver output file (sets multi_session=false)\n"
           "  --output-dir <dir>    Override receiver output dir (sets multi_session=true)\n"
           "  -h, --help            Show this help message\n",
           prog);
}

int main(int argc, char *argv[]) {
    const char *config_path = "config.json";
    bool explicit_config = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "--config") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value after --config\n");
                return 1;
            }
            config_path = argv[++i];
            explicit_config = true;
        }
    }

    VsiAppConfig app;
    vsi_app_config_defaults(&app);

    if (explicit_config || access(config_path, R_OK) == 0) {
        if (vsi_app_config_load(config_path, &app) < 0) {
            return 1;
        }
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0) {
            i++;
        } else if (strcmp(argv[i], "--role") == 0 && (i + 1) < argc) {
            if (vsi_parse_role(argv[++i], &app.role) < 0) {
                fprintf(stderr, "Invalid role '%s' (use 'sender' or 'receiver')\n", argv[i]);
                return 1;
            }
        } else if (strcmp(argv[i], "--bind-ip") == 0 && (i + 1) < argc) {
            snprintf(app.bind_ip, sizeof(app.bind_ip), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--remote-ip") == 0 && (i + 1) < argc) {
            snprintf(app.remote_ip, sizeof(app.remote_ip), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--port") == 0 && (i + 1) < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid port: %s\n", argv[i]);
                return 1;
            }
            app.port = (uint16_t)p;
        } else if (strcmp(argv[i], "--cc-config") == 0 && (i + 1) < argc) {
            snprintf(app.cc_config_path, sizeof(app.cc_config_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--profile") == 0 && (i + 1) < argc) {
            snprintf(app.profile, sizeof(app.profile), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--input") == 0 && (i + 1) < argc) {
            snprintf(app.input_file, sizeof(app.input_file), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--output-file") == 0 && (i + 1) < argc) {
            snprintf(app.output_file, sizeof(app.output_file), "%s", argv[++i]);
            app.multi_session = false;
        } else if (strcmp(argv[i], "--output-dir") == 0 && (i + 1) < argc) {
            snprintf(app.output_dir, sizeof(app.output_dir), "%s", argv[++i]);
            app.multi_session = true;
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    CcConfig cc;
    cc_config_defaults(&cc);

    const char *prof_override = (app.profile[0] != '\0') ? app.profile : NULL;
    if (app.cc_config_path[0] != '\0' && access(app.cc_config_path, R_OK) == 0) {
        if (cc_config_load(app.cc_config_path, prof_override, &cc) < 0) {
            return 1;
        }
    } else if (prof_override != NULL) {
        fprintf(stderr, "Profile '%s' requested but CC config '%s' not found\n",
                prof_override, app.cc_config_path);
        return 1;
    }

    if (app.role == VSI_ROLE_SENDER) {
        return vsi_sender_run(&app, &cc);
    }
    return vsi_receiver_run(&app, &cc);
}
