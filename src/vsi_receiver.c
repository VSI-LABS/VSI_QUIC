#define _POSIX_C_SOURCE 200809L

#include "vsi_receiver.h"
#include "vsi_protocol.h"
#include "vsi_util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT   8086
#define FILE_BUF_SZ    (256 * 1024)
#define POLL_IDLE_MS   5
#define IDLE_ABORT_US  20000000ULL
#define DRAIN_TIME_US  2000000ULL
#define MAX_SESSIONS   16

typedef struct {
    bool     occupied;
    uint32_t seq;
    size_t   len;
    uint8_t  data[MAX_PAYLOAD_V3];
} RecvSlot;

typedef enum {
    SESS_FREE = 0,
    SESS_ACTIVE = 1,
    SESS_DRAINING = 2
} SessionState;

typedef struct {
    SessionState       state;
    uint64_t           conn_id;
    struct sockaddr_in client_addr;
    socklen_t          client_len;
    FILE              *fp;
    uint32_t           max_window;
    uint32_t           ack_every_n;
    uint32_t           expected_seq;
    uint32_t           max_seq_allowed;
    uint32_t           unacked_count;
    uint32_t           ooo_count;
    uint32_t           ooo_buffered;
    size_t             total_bytes;
    RecvSlot          *slots;
    bool               started;
    struct timespec    t_start;
    uint64_t           last_rx_us;
    uint64_t           drain_until_us;
    char               out_path[768];
} Session;

static volatile sig_atomic_t g_stop = 0;

static void handle_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

static void sanitize_filename(const char *in, char *out, size_t cap) {
    if (in == NULL || in[0] == '\0') {
        snprintf(out, cap, "transfer.bin");
        return;
    }
    const char *base = strrchr(in, '/');
    base = (base != NULL && base[1] != '\0') ? (base + 1) : in;
    size_t j = 0;
    for (size_t i = 0; base[i] != '\0' && j + 1 < cap; i++) {
        char c = base[i];
        if (c == '/' || c == '\\' || (c == '.' && base[i + 1] == '.')) {
            c = '_';
        }
        out[j++] = c;
    }
    if (j == 0) {
        snprintf(out, cap, "transfer.bin");
    } else {
        out[j] = '\0';
    }
}

static uint8_t build_sack_ranges(const RecvSlot *slots, uint32_t max_window,
                                 uint32_t expected_seq, SackRangeV3 *ranges) {
    uint8_t count = 0;
    bool in_run = false;
    uint32_t run_start = 0;
    uint32_t run_end = 0;

    for (uint32_t off = 1; off < max_window; off++) {
        uint32_t s = expected_seq + off;
        const RecvSlot *slot = &slots[s % max_window];
        bool present = (slot->occupied && slot->seq == s);

        if (present) {
            if (!in_run) {
                in_run = true;
                run_start = s;
            }
            run_end = s;
        } else if (in_run) {
            if (count < MAX_SACK_RANGES_V3) {
                ranges[count].start = run_start;
                ranges[count].end = run_end;
                count++;
            }
            in_run = false;
        }
    }

    if (in_run && count < MAX_SACK_RANGES_V3) {
        ranges[count].start = run_start;
        ranges[count].end = run_end;
        count++;
    }
    return count;
}

static uint32_t compute_max_seq_allowed(const Session *s, bool disk_stalled) {
    uint32_t free_slots = (s->max_window > s->ooo_buffered)
                              ? (s->max_window - s->ooo_buffered)
                              : 0;
    if (disk_stalled) {
        uint32_t half = free_slots / 2;
        free_slots = (half > s->ack_every_n) ? half : s->ack_every_n;
        if (free_slots > s->max_window) {
            free_slots = s->max_window;
        }
    }
    return s->expected_seq + free_slots;
}

static void send_sack(int sockfd, const struct sockaddr_in *client_addr,
                      socklen_t addr_len, uint64_t conn_id, uint32_t cum_ack,
                      uint32_t max_seq_allowed, const SackRangeV3 *ranges, uint8_t num_ranges) {
    uint8_t sack_buf[MAX_SACK_PACKET_V3];
    ssize_t encoded = encode_sack_v3(sack_buf, sizeof(sack_buf),
                                     conn_id, cum_ack, max_seq_allowed, ranges, num_ranges);
    if (encoded < 0) {
        return;
    }
    if (sendto(sockfd, sack_buf, (size_t)encoded, 0,
               (const struct sockaddr *)client_addr, addr_len) < 0) {
        perror("sendto SACK failed");
    }
}

static void send_window_update(int sockfd, const struct sockaddr_in *client_addr,
                               socklen_t addr_len, uint64_t conn_id,
                               uint32_t max_seq_allowed) {
    uint8_t buf[WINDOW_UPDATE_SIZE];
    ssize_t encoded = encode_window_update_v3(buf, sizeof(buf), conn_id, max_seq_allowed);
    if (encoded < 0) {
        return;
    }
    if (sendto(sockfd, buf, (size_t)encoded, 0,
               (const struct sockaddr *)client_addr, addr_len) < 0) {
        perror("sendto WINDOW_UPDATE failed");
    }
}

static void send_hello_ack(int sockfd, const struct sockaddr_in *client_addr,
                           socklen_t addr_len, uint64_t conn_id,
                           uint16_t max_window, uint16_t ack_every, uint8_t status) {
    uint8_t buf[HELLO_ACK_SIZE];
    ssize_t encoded = encode_hello_ack_v3(buf, sizeof(buf), conn_id,
                                          max_window, ack_every, status);
    if (encoded < 0) {
        return;
    }
    if (sendto(sockfd, buf, (size_t)encoded, 0,
               (const struct sockaddr *)client_addr, addr_len) < 0) {
        perror("sendto HELLO_ACK failed");
    }
}

static void free_session(Session *s) {
    if (s->fp != NULL) {
        fclose(s->fp);
        s->fp = NULL;
    }
    if (s->slots != NULL) {
        free(s->slots);
        s->slots = NULL;
    }
    memset(s, 0, sizeof(*s));
    s->state = SESS_FREE;
}

static Session *find_session(Session *sessions, uint64_t conn_id) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (sessions[i].state != SESS_FREE && sessions[i].conn_id == conn_id) {
            return &sessions[i];
        }
    }
    return NULL;
}

static Session *alloc_session(Session *sessions) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (sessions[i].state == SESS_FREE) {
            return &sessions[i];
        }
    }
    return NULL;
}

int vsi_receiver_run(const VsiAppConfig *app, const CcConfig *cc_cfg) {
    if (app == NULL || cc_cfg == NULL) {
        return 1;
    }

    g_stop = 0;

    bool multi_mode = app->multi_session;
    const char *output_target = multi_mode ? app->output_dir : app->output_file;
    if (output_target[0] == '\0') {
        fprintf(stderr, "Missing receiver.%s in config\n",
                multi_mode ? "output_dir" : "output_file");
        return 1;
    }

    int port = (int)app->port;
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %d\n", port);
        return 1;
    }

    CcConfig cfg = *cc_cfg;
    uint32_t cfg_max_window = cfg.max_window;
    uint32_t cfg_ack_every = cfg.ack_every_n;

    if (multi_mode) {
        if (mkdir(output_target, 0755) < 0 && errno != EEXIST) {
            perror("mkdir output_dir failed");
            return 1;
        }
    }

    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        return 1;
    }

    int reuse = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    int buf_sz = (int)(cfg.socket_buf_kb * 1024U);
    setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
    setsockopt(sockfd, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));

    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons((uint16_t)port);
    if (app->bind_ip[0] == '\0' || strcmp(app->bind_ip, "0.0.0.0") == 0) {
        serv_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, app->bind_ip, &serv_addr.sin_addr) <= 0) {
        fprintf(stderr, "Invalid bind_ip: %s\n", app->bind_ip);
        close(sockfd);
        return 1;
    }

    if (bind(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("bind failed");
        close(sockfd);
        return 1;
    }

    if (multi_mode) {
        printf("Listening on UDP port %d (VSI-QUIC multi-session, profile=%s, max_window=%u, ack_every=%u), dir=%s\n",
               port, cfg.profile_name, cfg_max_window, cfg_ack_every, output_target);
    } else {
        printf("Listening on UDP port %d (VSI-QUIC, profile=%s, max_window=%u, ack_every=%u), writing to %s\n",
               port, cfg.profile_name, cfg_max_window, cfg_ack_every, output_target);
    }
    fflush(stdout);

    Session sessions[MAX_SESSIONS];
    memset(sessions, 0, sizeof(sessions));

    uint8_t rx_buf[MAX_PACKET_V3];
    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    int exit_code = 0;
    bool done = false;

    while (!done && !g_stop) {
        int pr = poll(&pfd, 1, POLL_IDLE_MS);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll failed");
            exit_code = 1;
            break;
        }

        uint64_t t_now = now_us();

        if (pr == 0) {
            /* Periodic SACK flush, drain expiry, and idle-session sweep */
            for (int i = 0; i < MAX_SESSIONS; i++) {
                Session *s = &sessions[i];
                if (s->state == SESS_ACTIVE) {
                    if (s->unacked_count > 0) {
                        SackRangeV3 ranges[MAX_SACK_RANGES_V3];
                        uint8_t nr = build_sack_ranges(s->slots, s->max_window,
                                                       s->expected_seq, ranges);
                        s->max_seq_allowed = compute_max_seq_allowed(s, false);
                        send_sack(sockfd, &s->client_addr, s->client_len,
                                  s->conn_id, s->expected_seq, s->max_seq_allowed, ranges, nr);
                        s->unacked_count = 0;
                    } else {
                        uint32_t new_max = compute_max_seq_allowed(s, false);
                        if (new_max > s->max_seq_allowed) {
                            s->max_seq_allowed = new_max;
                            send_window_update(sockfd, &s->client_addr, s->client_len,
                                               s->conn_id, s->max_seq_allowed);
                        }
                    }
                    if ((t_now - s->last_rx_us) >= IDLE_ABORT_US) {
                        fprintf(stderr, "[Session %016llx] Idle timeout (20s); closing\n",
                                (unsigned long long)s->conn_id);
                        free_session(s);
                        if (!multi_mode) {
                            exit_code = 1;
                            done = true;
                            break;
                        }
                    }
                } else if (s->state == SESS_DRAINING && t_now >= s->drain_until_us) {
                    free_session(s);
                }
            }
            continue;
        }

        for (int batch = 0; batch < 16 && !done; batch++) {
            struct sockaddr_in src_addr;
            socklen_t src_len = sizeof(src_addr);
            ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), MSG_DONTWAIT,
                                 (struct sockaddr *)&src_addr, &src_len);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                perror("recvfrom failed");
                break;
            }

            PacketV3 pkt;
            if (decode_packet_v3(rx_buf, (size_t)n, &pkt) < 0 || pkt.conn_id == 0) {
                continue;
            }

            t_now = now_us();
            Session *s = find_session(sessions, pkt.conn_id);

            if (pkt.type == PKT_HELLO) {
                if (s != NULL) {
                    /* Duplicate HELLO: idempotently resend HELLO_ACK */
                    s->client_addr = src_addr;
                    s->client_len = src_len;
                    s->last_rx_us = t_now;
                    send_hello_ack(sockfd, &s->client_addr, s->client_len,
                                   s->conn_id, (uint16_t)s->max_window,
                                   (uint16_t)s->ack_every_n, HELLO_OK);
                    continue;
                }

                /* In single-file mode, reject if another session is already active */
                if (!multi_mode) {
                    bool active_exists = false;
                    for (int i = 0; i < MAX_SESSIONS; i++) {
                        if (sessions[i].state == SESS_ACTIVE) {
                            active_exists = true;
                            break;
                        }
                    }
                    if (active_exists) {
                        send_hello_ack(sockfd, &src_addr, src_len, pkt.conn_id, 0, 0, HELLO_BUSY);
                        continue;
                    }
                }

                Session *ns = alloc_session(sessions);
                if (ns == NULL) {
                    send_hello_ack(sockfd, &src_addr, src_len, pkt.conn_id, 0, 0, HELLO_BUSY);
                    continue;
                }

                uint32_t agreed_win = (pkt.max_window >= 16 && pkt.max_window < cfg_max_window)
                                          ? pkt.max_window
                                          : cfg_max_window;

                memset(ns, 0, sizeof(*ns));
                if (multi_mode) {
                    char safe_name[MAX_FILENAME_V3 + 1];
                    sanitize_filename(pkt.filename, safe_name, sizeof(safe_name));
                    snprintf(ns->out_path, sizeof(ns->out_path), "%s/%016llx_%s",
                             output_target, (unsigned long long)pkt.conn_id, safe_name);
                } else {
                    snprintf(ns->out_path, sizeof(ns->out_path), "%s", output_target);
                }

                ns->fp = fopen(ns->out_path, "wb");
                if (ns->fp == NULL) {
                    perror("fopen session output failed");
                    send_hello_ack(sockfd, &src_addr, src_len, pkt.conn_id, 0, 0, HELLO_ERR);
                    continue;
                }
                setvbuf(ns->fp, NULL, _IOFBF, FILE_BUF_SZ);

                ns->slots = calloc(agreed_win, sizeof(RecvSlot));
                if (ns->slots == NULL) {
                    fclose(ns->fp);
                    ns->fp = NULL;
                    send_hello_ack(sockfd, &src_addr, src_len, pkt.conn_id, 0, 0, HELLO_ERR);
                    continue;
                }

                ns->state = SESS_ACTIVE;
                ns->conn_id = pkt.conn_id;
                ns->client_addr = src_addr;
                ns->client_len = src_len;
                ns->max_window = agreed_win;
                ns->ack_every_n = (cfg_ack_every <= agreed_win) ? cfg_ack_every : agreed_win;
                ns->max_seq_allowed = agreed_win;
                ns->ooo_buffered = 0;
                ns->last_rx_us = t_now;

                char ip_str[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &src_addr.sin_addr, ip_str, sizeof(ip_str));
                printf("[Session %016llx] Handshake OK from %s:%d -> %s (window=%u, ack_every=%u)\n",
                       (unsigned long long)ns->conn_id, ip_str, ntohs(src_addr.sin_port),
                       ns->out_path, ns->max_window, ns->ack_every_n);
                fflush(stdout);

                send_hello_ack(sockfd, &ns->client_addr, ns->client_len,
                               ns->conn_id, (uint16_t)ns->max_window,
                               (uint16_t)ns->ack_every_n, HELLO_OK);
                continue;
            }

            if (s == NULL) {
                /* Unknown / expired conn_id: ignore to prevent stale-session poisoning */
                continue;
            }

            /* Connection Migration: update client_addr if source IP or port changed */
            if (src_addr.sin_addr.s_addr != s->client_addr.sin_addr.s_addr ||
                src_addr.sin_port != s->client_addr.sin_port) {
                char new_ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &src_addr.sin_addr, new_ip, sizeof(new_ip));
                printf("[Session %016llx] Connection migrated -> %s:%d\n",
                       (unsigned long long)s->conn_id, new_ip, ntohs(src_addr.sin_port));
                s->client_addr = src_addr;
                s->client_len = src_len;
            }
            s->last_rx_us = t_now;

            if (s->state == SESS_DRAINING) {
                if (pkt.type == PKT_FIN_V3) {
                    send_sack(sockfd, &s->client_addr, s->client_len,
                              s->conn_id, s->expected_seq + 1,
                              s->expected_seq + s->max_window, NULL, 0);
                }
                continue;
            }

            if (pkt.type == PKT_WINDOW_UPDATE) {
                s->max_seq_allowed = compute_max_seq_allowed(s, false);
                send_window_update(sockfd, &s->client_addr, s->client_len,
                                   s->conn_id, s->max_seq_allowed);
                continue;
            }

            if (pkt.type == PKT_DATA_V3) {
                if (!s->started) {
                    clock_gettime(CLOCK_MONOTONIC, &s->t_start);
                    s->started = true;
                }

                bool send_sack_now = false;
                bool disk_stalled = false;

                if (pkt.seq == s->expected_seq) {
                    if (pkt.payload_len > 0) {
                        uint64_t wr0 = now_us();
                        if (fwrite(pkt.payload, 1, pkt.payload_len, s->fp) != pkt.payload_len) {
                            perror("fwrite failed");
                            free_session(s);
                            if (!multi_mode) {
                                exit_code = 1;
                                done = true;
                            }
                            continue;
                        }
                        if ((now_us() - wr0) >= 5000ULL) {
                            disk_stalled = true;
                        }
                        s->total_bytes += pkt.payload_len;
                    }
                    s->expected_seq++;
                    s->unacked_count++;
                    s->ooo_count = 0;

                    while (true) {
                        RecvSlot *slot = &s->slots[s->expected_seq % s->max_window];
                        if (!slot->occupied || slot->seq != s->expected_seq) {
                            break;
                        }
                        if (slot->len > 0) {
                            uint64_t wr0 = now_us();
                            if (fwrite(slot->data, 1, slot->len, s->fp) != slot->len) {
                                perror("fwrite failed");
                                free_session(s);
                                if (!multi_mode) {
                                    exit_code = 1;
                                    done = true;
                                }
                                break;
                            }
                            if ((now_us() - wr0) >= 5000ULL) {
                                disk_stalled = true;
                            }
                            s->total_bytes += slot->len;
                        }
                        slot->occupied = false;
                        if (s->ooo_buffered > 0) {
                            s->ooo_buffered--;
                        }
                        s->expected_seq++;
                        s->unacked_count++;
                    }
                    if (done) {
                        continue;
                    }
                } else if (pkt.seq > s->expected_seq &&
                           pkt.seq < s->expected_seq + s->max_window) {
                    RecvSlot *slot = &s->slots[pkt.seq % s->max_window];
                    if (!slot->occupied || slot->seq != pkt.seq) {
                        if (!slot->occupied) {
                            s->ooo_buffered++;
                        }
                        slot->occupied = true;
                        slot->seq = pkt.seq;
                        slot->len = pkt.payload_len;
                        if (pkt.payload_len > 0) {
                            memcpy(slot->data, pkt.payload, pkt.payload_len);
                        }
                    }
                    s->ooo_count++;
                    if (s->ooo_count <= 3 || (s->ooo_count % 4) == 0) {
                        send_sack_now = true;
                    }
                } else if (pkt.seq < s->expected_seq) {
                    send_sack_now = true;
                }

                if (send_sack_now || s->unacked_count >= s->ack_every_n) {
                    SackRangeV3 ranges[MAX_SACK_RANGES_V3];
                    uint8_t nr = build_sack_ranges(s->slots, s->max_window,
                                                   s->expected_seq, ranges);
                    s->max_seq_allowed = compute_max_seq_allowed(s, disk_stalled);
                    send_sack(sockfd, &s->client_addr, s->client_len,
                              s->conn_id, s->expected_seq, s->max_seq_allowed, ranges, nr);
                    s->unacked_count = 0;
                }
            } else if (pkt.type == PKT_FIN_V3) {
                if (pkt.seq == s->expected_seq) {
                    fflush(s->fp);
                    fclose(s->fp);
                    s->fp = NULL;

                    struct timespec ts_gap = {0, 2000000L};
                    for (int k = 0; k < 3; k++) {
                        send_sack(sockfd, &s->client_addr, s->client_len,
                                  s->conn_id, s->expected_seq + 1,
                                  s->expected_seq + s->max_window, NULL, 0);
                        if (k < 2) {
                            nanosleep(&ts_gap, NULL);
                        }
                    }

                    struct timespec t_end;
                    clock_gettime(CLOCK_MONOTONIC, &t_end);
                    if (!s->started) {
                        s->t_start = t_end;
                    }
                    char tag[64];
                    snprintf(tag, sizeof(tag), "VSI-QUIC:%016llx",
                             (unsigned long long)s->conn_id);
                    print_summary(tag, s->total_bytes, elapsed_sec(s->t_start, t_end));
                    fflush(stdout);

                    if (!multi_mode) {
                        free_session(s);
                        done = true;
                    } else {
                        free(s->slots);
                        s->slots = NULL;
                        s->state = SESS_DRAINING;
                        s->drain_until_us = now_us() + DRAIN_TIME_US;
                    }
                } else {
                    SackRangeV3 ranges[MAX_SACK_RANGES_V3];
                    uint8_t nr = build_sack_ranges(s->slots, s->max_window,
                                                   s->expected_seq, ranges);
                    s->max_seq_allowed = compute_max_seq_allowed(s, false);
                    send_sack(sockfd, &s->client_addr, s->client_len,
                              s->conn_id, s->expected_seq, s->max_seq_allowed, ranges, nr);
                }
            } else if (pkt.type == PKT_CLOSE_V3) {
                free_session(s);
                if (!multi_mode) {
                    exit_code = 1;
                    done = true;
                }
            }
        }
    }

    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (sessions[i].state != SESS_FREE) {
            free_session(&sessions[i]);
        }
    }
    close(sockfd);
    return exit_code;
}
