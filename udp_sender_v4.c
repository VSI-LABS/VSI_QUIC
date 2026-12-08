#define _POSIX_C_SOURCE 200809L

#include "bench_util.h"
#include "cc.h"
#include "config.h"
#include "protocol_v4.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_SLOT_RETRIES   40
#define MAX_RETX_PER_PASS  8
#define RTO_SCAN_INTERVAL  2000
#define HS_MAX_RETRIES     10
#define HS_TIMEOUT_MS      500
#define FIN_MAX_RETRIES    10
#define FIN_TIMEOUT_MS     200

typedef enum {
    SLOT_EMPTY = 0,
    SLOT_IN_FLIGHT = 1,
    SLOT_ACKED = 2
} SlotState;

typedef struct {
    SlotState state;
    uint32_t  seq;
    size_t    len;
    uint64_t  sent_us;
    int       retries;
    bool      retransmitted;
    uint8_t   data[MAX_PAYLOAD_V3];
} SendSlot;

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

static uint64_t generate_conn_id(void) {
    uint64_t cid = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, &cid, sizeof(cid));
        close(fd);
        if (n == (ssize_t)sizeof(cid) && cid != 0) {
            return cid;
        }
    }
    cid = now_us() ^ ((uint64_t)getpid() << 32) ^ 0x9E3779B97F4A7C15ULL;
    return (cid == 0) ? 1ULL : cid;
}

static const char *path_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return (slash != NULL && slash[1] != '\0') ? (slash + 1) : path;
}

static int send_slot_packet(int sockfd, const struct sockaddr_in *serv_addr,
                            uint64_t conn_id, const SendSlot *slot) {
    uint8_t tx_buf[MAX_PACKET_V3];
    ssize_t encoded = encode_data_v3(tx_buf, sizeof(tx_buf),
                                     conn_id, slot->seq, slot->data, slot->len);
    if (encoded < 0) {
        return -1;
    }
    ssize_t sent = sendto(sockfd, tx_buf, (size_t)encoded, 0,
                          (const struct sockaddr *)serv_addr, sizeof(*serv_addr));
    return (sent < 0) ? -1 : 0;
}

static int do_handshake(int sockfd, const struct sockaddr_in *serv_addr,
                        uint64_t conn_id, uint16_t req_window, uint16_t req_ack_every,
                        uint64_t file_size, const char *filename,
                        uint16_t *agreed_window, uint16_t *agreed_ack_every,
                        uint64_t *hs_rtt_us) {
    uint8_t tx_buf[MAX_PACKET_V3];
    ssize_t hello_len = encode_hello_v3(tx_buf, sizeof(tx_buf), conn_id,
                                        req_window, req_ack_every,
                                        file_size, filename);
    if (hello_len < 0) {
        return -1;
    }

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    uint8_t rx_buf[MAX_PACKET_V3];

    for (int attempt = 1; attempt <= HS_MAX_RETRIES; attempt++) {
        uint64_t t_sent = now_us();
        if (sendto(sockfd, tx_buf, (size_t)hello_len, 0,
                   (const struct sockaddr *)serv_addr, sizeof(*serv_addr)) < 0) {
            perror("sendto HELLO failed");
            return -1;
        }

        uint64_t deadline = t_sent + (uint64_t)HS_TIMEOUT_MS * 1000ULL;
        while (true) {
            uint64_t t = now_us();
            if (t >= deadline) {
                break;
            }
            int wait_ms = (int)((deadline - t + 999ULL) / 1000ULL);
            int pr = poll(&pfd, 1, wait_ms);
            if (pr <= 0) {
                break;
            }

            ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), MSG_DONTWAIT, NULL, NULL);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                continue;
            }

            PacketV3 pkt;
            if (decode_packet_v3(rx_buf, (size_t)n, &pkt) < 0 ||
                pkt.conn_id != conn_id || pkt.type != PKT_HELLO_ACK) {
                continue;
            }

            if (pkt.status != HELLO_OK) {
                fprintf(stderr, "Handshake rejected by receiver (status=%u)\n", pkt.status);
                return -1;
            }

            *agreed_window = (pkt.max_window > 0 && pkt.max_window < req_window)
                                 ? pkt.max_window
                                 : req_window;
            *agreed_ack_every = pkt.ack_every;
            *hs_rtt_us = now_us() - t_sent;
            if (*hs_rtt_us == 0) {
                *hs_rtt_us = 1;
            }
            return 0;
        }
    }

    fprintf(stderr, "Handshake timed out after %d attempts\n", HS_MAX_RETRIES);
    return -1;
}

static void print_v3_progress(const char *algo_name, size_t done, size_t total,
                              int *last_pct, uint32_t cwnd, uint64_t srtt_us,
                              uint64_t retx) {
    int pct = (total > 0) ? (int)(((unsigned long long)done * 100ULL) / total) : 100;
    if (pct > 100) {
        pct = 100;
    } else if (pct < 0) {
        pct = 0;
    }
    if (pct == *last_pct) {
        return;
    }
    *last_pct = pct;

    const int width = 30;
    int filled = (pct * width) / 100;
    char bar[31];
    for (int i = 0; i < width; i++) {
        bar[i] = (i < filled) ? '#' : '.';
    }
    bar[width] = '\0';

    double done_mb = (double)done / (1024.0 * 1024.0);
    double total_mb = (double)total / (1024.0 * 1024.0);
    double rtt_ms = (double)srtt_us / 1000.0;
    printf("\r[UDP-v4:%s] [%s] %3d%% (%.2f / %.2f MB) cwnd=%u rtt=%.2fms retx=%llu   ",
           algo_name, bar, pct, done_mb, total_mb, cwnd, rtt_ms,
           (unsigned long long)retx);
    fflush(stdout);
}

static int send_fin_and_wait(int sockfd, const struct sockaddr_in *serv_addr,
                             uint64_t conn_id, uint32_t fin_seq) {
    uint8_t fin_buf[HEADER_SIZE_V3];
    ssize_t fin_len = encode_fin_v3(fin_buf, sizeof(fin_buf), conn_id, fin_seq);
    if (fin_len < 0) {
        return -1;
    }

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    uint8_t rx_buf[MAX_PACKET_V3];

    for (int attempt = 1; attempt <= FIN_MAX_RETRIES; attempt++) {
        if (sendto(sockfd, fin_buf, (size_t)fin_len, 0,
                   (const struct sockaddr *)serv_addr, sizeof(*serv_addr)) < 0) {
            perror("sendto FIN failed");
            return -1;
        }

        uint64_t deadline = now_us() + (uint64_t)FIN_TIMEOUT_MS * 1000ULL;
        while (true) {
            uint64_t t = now_us();
            if (t >= deadline) {
                break;
            }
            int wait_ms = (int)((deadline - t + 999ULL) / 1000ULL);
            int pr = poll(&pfd, 1, wait_ms);
            if (pr <= 0) {
                break;
            }
            ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), MSG_DONTWAIT, NULL, NULL);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                continue;
            }
            PacketV3 pkt;
            if (decode_packet_v3(rx_buf, (size_t)n, &pkt) == 0 &&
                pkt.conn_id == conn_id &&
                pkt.type == PKT_SACK_V3 && pkt.seq >= fin_seq + 1) {
                return 0;
            }
        }
    }

    fprintf(stderr, "\nFailed to receive FIN ACK for seq=%u\n", fin_seq);
    return -1;
}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        fprintf(stderr,
                "Usage:\n"
                "  %s <receiver_ip> <port> <input_file> [--config cc_config.json] [--profile name]\n"
                "  %s <receiver_ip> <port> <input_file> <cc_algo> [max_window]\n"
                "  cc_algo: newreno | cubic | bbr\n",
                argv[0], argv[0]);
        return 1;
    }

    const char *receiver_ip = argv[1];
    int port = atoi(argv[2]);
    const char *input_path = argv[3];

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %s\n", argv[2]);
        return 1;
    }

    const char *config_path = NULL;
    const char *profile_name = NULL;
    const char *pos_algo = NULL;
    const char *pos_win = NULL;

    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 && (i + 1) < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--profile") == 0 && (i + 1) < argc) {
            profile_name = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        } else if (pos_algo == NULL) {
            pos_algo = argv[i];
        } else if (pos_win == NULL) {
            pos_win = argv[i];
        } else {
            fprintf(stderr, "Unexpected argument: %s\n", argv[i]);
            return 1;
        }
    }

    CcConfig cfg;
    cc_config_defaults(&cfg);

    if (config_path != NULL) {
        if (cc_config_load(config_path, profile_name, &cfg) < 0) {
            return 1;
        }
    } else if (access("cc_config.json", R_OK) == 0) {
        if (cc_config_load("cc_config.json", profile_name, &cfg) < 0) {
            return 1;
        }
    } else if (profile_name != NULL) {
        fprintf(stderr, "--profile specified but cc_config.json not found\n");
        return 1;
    }

    if (pos_algo != NULL) {
        if (cc_parse_algo(pos_algo, &cfg.algo) < 0) {
            fprintf(stderr, "Unknown cc_algo '%s' (use: newreno | cubic | bbr)\n", pos_algo);
            return 1;
        }
    }
    if (pos_win != NULL) {
        int w = atoi(pos_win);
        if (w < 16 || w > 4096) {
            fprintf(stderr, "Invalid max_window (16..4096): %d\n", w);
            return 1;
        }
        cfg.max_window = (uint32_t)w;
    }

    FILE *fp = fopen(input_path, "rb");
    if (fp == NULL) {
        perror("fopen failed");
        return 1;
    }

    struct stat st;
    if (fstat(fileno(fp), &st) < 0) {
        perror("fstat failed");
        fclose(fp);
        return 1;
    }
    size_t file_size = (size_t)st.st_size;

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        fclose(fp);
        return 1;
    }

    int buf_sz = (int)(cfg.socket_buf_kb * 1024U);
    setsockopt(sockfd, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
    setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));

    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, receiver_ip, &serv_addr.sin_addr) <= 0) {
        perror("invalid receiver address");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    uint64_t conn_id = generate_conn_id();
    uint16_t agreed_window = (uint16_t)cfg.max_window;
    uint16_t agreed_ack_every = (uint16_t)cfg.ack_every_n;
    uint64_t hs_rtt_us = 0;

    if (do_handshake(sockfd, &serv_addr, conn_id,
                     (uint16_t)cfg.max_window, (uint16_t)cfg.ack_every_n,
                     (uint64_t)file_size, path_basename(input_path),
                     &agreed_window, &agreed_ack_every, &hs_rtt_us) < 0) {
        close(sockfd);
        fclose(fp);
        return 1;
    }

    CcAlgo algo = cfg.algo;
    uint32_t max_window = agreed_window;

    SendSlot *slots = calloc(max_window, sizeof(SendSlot));
    if (slots == NULL) {
        perror("calloc slots failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    CongestionController cc;
    uint64_t t_init = now_us();
    cc_init_config(&cc, algo, max_window, cfg.initial_cwnd,
                   cfg.rto_min_ms, cfg.rto_max_ms, cfg.pacing_enabled, t_init);
    cc_on_ack(&cc, 0, 0, hs_rtt_us, 0, t_init);

    printf("[UDP-v4] conn_id=%016llx profile=%s algo=%s max_window=%u ack_every=%u hs_rtt=%.2fms pacing=%s\n",
           (unsigned long long)conn_id, cfg.profile_name, cc_algo_name(algo),
           max_window, agreed_ack_every, (double)hs_rtt_us / 1000.0,
           cfg.pacing_enabled ? "on" : "off");

    uint32_t base = 0;
    uint32_t next_seq = 0;
    uint32_t packets_in_flight = 0;
    bool eof_reached = false;
    size_t total_bytes = 0;
    size_t acked_bytes = 0;
    uint64_t total_retx = 0;
    int last_pct = -1;
    uint64_t next_send_us = t_init;
    uint64_t last_rto_scan_us = t_init;

    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    uint8_t rx_buf[MAX_PACKET_V3];

    while (!eof_reached || base < next_seq) {
        uint64_t t_now = now_us();
        uint32_t eff_win = cc_effective_window(&cc);

        /* 1. Fill window: respect both receive-window (next_seq - base < max_window)
         *    and congestion-window (packets_in_flight < eff_win), paced by CC. */
        while (!eof_reached && (next_seq - base) < max_window &&
               packets_in_flight < eff_win) {
            t_now = now_us();
            if (t_now < next_send_us) {
                break;
            }

            SendSlot *slot = &slots[next_seq % max_window];
            size_t bytes_read = fread(slot->data, 1, MAX_PAYLOAD_V3, fp);
            if (bytes_read > 0) {
                slot->state = SLOT_IN_FLIGHT;
                slot->seq = next_seq;
                slot->len = bytes_read;
                slot->sent_us = t_now;
                slot->retries = 0;
                slot->retransmitted = false;

                if (send_slot_packet(sockfd, &serv_addr, conn_id, slot) < 0) {
                    perror("sendto failed");
                    free(slots);
                    close(sockfd);
                    fclose(fp);
                    return 1;
                }
                total_bytes += bytes_read;
                next_seq++;
                packets_in_flight++;

                uint64_t pacing = cc_pacing_interval_us(&cc);
                next_send_us = (t_now > next_send_us ? t_now : next_send_us) + pacing;
                eff_win = cc_effective_window(&cc);
            } else {
                if (ferror(fp)) {
                    perror("fread failed");
                    free(slots);
                    close(sockfd);
                    fclose(fp);
                    return 1;
                }
                eof_reached = true;
            }
        }

        /* 2. Compute poll timeout without stalling sub-ms pacing */
        int timeout_ms = 5;
        t_now = now_us();
        if (!eof_reached && (next_seq - base) < max_window &&
            packets_in_flight < eff_win) {
            if (t_now >= next_send_us || (next_send_us - t_now) < 1000ULL) {
                timeout_ms = 0;
            } else {
                uint64_t wait_ms = (next_send_us - t_now) / 1000ULL;
                timeout_ms = (wait_ms < 5) ? (int)wait_ms : 5;
            }
        }

        /* 3. Drain incoming SACKs matching conn_id */
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
            while (true) {
                ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), MSG_DONTWAIT, NULL, NULL);
                if (n < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    perror("recvfrom failed");
                    break;
                }

                PacketV3 pkt;
                if (decode_packet_v3(rx_buf, (size_t)n, &pkt) < 0 ||
                    pkt.conn_id != conn_id || pkt.type != PKT_SACK_V3) {
                    continue;
                }

                uint64_t rx_now = now_us();
                uint32_t newly_acked = 0;
                uint64_t rtt_sample = 0;

                /* Cumulative ACK */
                uint32_t largest_acked = 0;
                bool has_largest = false;
                uint32_t cum_target = (pkt.seq < next_seq) ? pkt.seq : next_seq;
                while (base < cum_target) {
                    SendSlot *slot = &slots[base % max_window];
                    if (slot->state != SLOT_EMPTY) {
                        if (slot->state == SLOT_IN_FLIGHT) {
                            newly_acked++;
                            if (packets_in_flight > 0) {
                                packets_in_flight--;
                            }
                            if (!slot->retransmitted && rx_now > slot->sent_us) {
                                rtt_sample = rx_now - slot->sent_us;
                            }
                        }
                        acked_bytes += slot->len;
                        slot->state = SLOT_EMPTY;
                    }
                    largest_acked = base;
                    has_largest = true;
                    base++;
                }

                /* Selective ACK ranges above base */
                for (uint8_t r = 0; r < pkt.num_ranges; r++) {
                    uint32_t start = pkt.ranges[r].start;
                    uint32_t end = pkt.ranges[r].end;
                    if (start > end || next_seq == 0 || end < base) {
                        continue;
                    }
                    if (start < base) {
                        start = base;
                    }
                    if (end >= next_seq) {
                        end = next_seq - 1;
                    }
                    if (!has_largest || end > largest_acked) {
                        largest_acked = end;
                        has_largest = true;
                    }
                    for (uint32_t s = start; s <= end; s++) {
                        SendSlot *slot = &slots[s % max_window];
                        if (slot->state == SLOT_IN_FLIGHT && slot->seq == s) {
                            slot->state = SLOT_ACKED;
                            newly_acked++;
                            if (packets_in_flight > 0) {
                                packets_in_flight--;
                            }
                            if (!slot->retransmitted && rx_now > slot->sent_us) {
                                rtt_sample = rx_now - slot->sent_us;
                            }
                        }
                    }
                }

                /* Slide base past leading SLOT_ACKED slots */
                while (base < next_seq) {
                    SendSlot *slot = &slots[base % max_window];
                    if (slot->state != SLOT_ACKED) {
                        break;
                    }
                    acked_bytes += slot->len;
                    slot->state = SLOT_EMPTY;
                    base++;
                }

                cc_on_ack(&cc, newly_acked, base, rtt_sample, packets_in_flight, rx_now);

                /* SACK hole detection across base .. largest_acked */
                if (has_largest && largest_acked > base) {
                    uint64_t first_thresh = cc.srtt_us / 2;
                    if (first_thresh < 2000ULL) {
                        first_thresh = 2000ULL;
                    }
                    uint64_t retry_thresh = cc.srtt_us + (cc.srtt_us / 4);
                    if (retry_thresh < 10000ULL) {
                        retry_thresh = 10000ULL;
                    }
                    bool hole_lost = false;
                    int retx_count = 0;
                    for (uint32_t s = base; s < largest_acked && retx_count < MAX_RETX_PER_PASS; s++) {
                        SendSlot *slot = &slots[s % max_window];
                        if (slot->state != SLOT_IN_FLIGHT) {
                            continue;
                        }
                        uint64_t thresh = slot->retransmitted ? retry_thresh : first_thresh;
                        if ((rx_now - slot->sent_us) >= thresh) {
                            slot->retries++;
                            if (slot->retries > MAX_SLOT_RETRIES) {
                                fprintf(stderr, "\nMax retries exceeded for seq=%u\n", slot->seq);
                                free(slots);
                                close(sockfd);
                                fclose(fp);
                                return 1;
                            }
                            if (send_slot_packet(sockfd, &serv_addr, conn_id, slot) < 0) {
                                perror("sendto hole retransmit failed");
                                free(slots);
                                close(sockfd);
                                fclose(fp);
                                return 1;
                            }
                            slot->sent_us = rx_now;
                            slot->retransmitted = true;
                            total_retx++;
                            retx_count++;
                            hole_lost = true;
                        }
                    }
                    if (hole_lost) {
                        cc_on_loss(&cc, next_seq, rx_now);
                    }
                }

                print_v3_progress(cc_algo_name(algo), acked_bytes, file_size, &last_pct,
                                  cc_effective_window(&cc), cc.srtt_us, total_retx);
            }
        }

        /* 4. Adaptive RTO scan (gated to at most once every RTO_SCAN_INTERVAL us) */
        t_now = now_us();
        if ((t_now - last_rto_scan_us) >= RTO_SCAN_INTERVAL) {
            last_rto_scan_us = t_now;
            bool rto_lost = false;
            int retx_count = 0;
            for (uint32_t s = base; s < next_seq && retx_count < MAX_RETX_PER_PASS; s++) {
                SendSlot *slot = &slots[s % max_window];
                if (slot->state == SLOT_IN_FLIGHT && (t_now - slot->sent_us) >= cc.rto_us) {
                    slot->retries++;
                    if (slot->retries > MAX_SLOT_RETRIES) {
                        fprintf(stderr, "\nMax retries exceeded for seq=%u\n", slot->seq);
                        free(slots);
                        close(sockfd);
                        fclose(fp);
                        return 1;
                    }
                    if (send_slot_packet(sockfd, &serv_addr, conn_id, slot) < 0) {
                        perror("sendto RTO retransmit failed");
                        free(slots);
                        close(sockfd);
                        fclose(fp);
                        return 1;
                    }
                    slot->sent_us = t_now;
                    slot->retransmitted = true;
                    total_retx++;
                    retx_count++;
                    rto_lost = true;
                }
            }
            if (rto_lost) {
                cc_on_loss(&cc, next_seq, t_now);
            }
        }
    }

    if (send_fin_and_wait(sockfd, &serv_addr, conn_id, next_seq) < 0) {
        free(slots);
        close(sockfd);
        fclose(fp);
        return 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &t_end);
    if (last_pct >= 0) {
        printf("\n");
    }

    char tag[64];
    snprintf(tag, sizeof(tag), "UDP-v4:%s Sender", cc_algo_name(algo));
    print_summary(tag, total_bytes, elapsed_sec(t_start, t_end));

    double min_rtt_ms = (cc.min_rtt_us != UINT64_MAX) ? ((double)cc.min_rtt_us / 1000.0) : 0.0;
    double avg_rtt_ms = cc_avg_rtt_ms(&cc);
    printf("[UDP-v4:%s Stats] peak_cwnd=%.1f min_rtt=%.2fms avg_rtt=%.2fms retransmits=%llu\n",
           cc_algo_name(algo), cc.peak_cwnd, min_rtt_ms, avg_rtt_ms,
           (unsigned long long)total_retx);

    free(slots);
    fclose(fp);
    close(sockfd);
    return 0;
}
