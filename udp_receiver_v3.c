#define _POSIX_C_SOURCE 200809L

#include "bench_util.h"
#include "config.h"
#include "protocol_v2.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT       8086
#define DEFAULT_MAX_WINDOW 512
#define DEFAULT_ACK_EVERY  16
#define UDP_BUF_SIZE       (1024 * 1024)
#define FILE_BUF_SZ        (256 * 1024)
#define POLL_IDLE_MS       5
#define IDLE_ABORT_US      20000000ULL

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

typedef struct {
    bool     occupied;
    uint32_t seq;
    size_t   len;
    uint8_t  data[MAX_PAYLOAD_V2];
} RecvSlot;

static uint8_t build_sack_ranges(const RecvSlot *slots, uint32_t max_window,
                                 uint32_t expected_seq, SackRange *ranges) {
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
            if (count < MAX_SACK_RANGES) {
                ranges[count].start = run_start;
                ranges[count].end = run_end;
                count++;
            }
            in_run = false;
        }
    }

    if (in_run && count < MAX_SACK_RANGES) {
        ranges[count].start = run_start;
        ranges[count].end = run_end;
        count++;
    }
    return count;
}

static void send_sack(int sockfd, const struct sockaddr_in *client_addr,
                      socklen_t addr_len, uint32_t cum_ack,
                      const SackRange *ranges, uint8_t num_ranges) {
    uint8_t sack_buf[MAX_SACK_PACKET];
    ssize_t encoded = encode_sack_v2(sack_buf, sizeof(sack_buf),
                                     cum_ack, ranges, num_ranges);
    if (encoded < 0) {
        return;
    }
    if (sendto(sockfd, sack_buf, (size_t)encoded, 0,
               (const struct sockaddr *)client_addr, addr_len) < 0) {
        perror("sendto SACK failed");
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr,
                "Usage:\n"
                "  %s <output_file> [--config cc_config.json] [--profile name]\n"
                "  %s <output_file> [port] [max_window] [ack_every_n]\n",
                argv[0], argv[0]);
        return 1;
    }

    const char *output_path = argv[1];
    const char *config_path = NULL;
    const char *profile_name = NULL;
    const char *pos_port = NULL;
    const char *pos_win = NULL;
    const char *pos_ack = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 && (i + 1) < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--profile") == 0 && (i + 1) < argc) {
            profile_name = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        } else if (pos_port == NULL) {
            pos_port = argv[i];
        } else if (pos_win == NULL) {
            pos_win = argv[i];
        } else if (pos_ack == NULL) {
            pos_ack = argv[i];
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

    int port = (pos_port != NULL) ? atoi(pos_port) : DEFAULT_PORT;
    int win_arg = (pos_win != NULL) ? atoi(pos_win) : (int)cfg.max_window;
    int ack_arg = (pos_ack != NULL) ? atoi(pos_ack) : (int)cfg.ack_every_n;

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %d\n", port);
        return 1;
    }
    if (win_arg < 16 || win_arg > 4096) {
        fprintf(stderr, "Invalid max_window (16..4096): %d\n", win_arg);
        return 1;
    }
    if (ack_arg <= 0 || ack_arg > win_arg) {
        fprintf(stderr, "Invalid ack_every_n (1..%d): %d\n", win_arg, ack_arg);
        return 1;
    }
    uint32_t max_window = (uint32_t)win_arg;
    uint32_t ack_every_n = (uint32_t)ack_arg;

    FILE *fp = fopen(output_path, "wb");
    if (fp == NULL) {
        perror("fopen failed");
        return 1;
    }
    setvbuf(fp, NULL, _IOFBF, FILE_BUF_SZ);

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        fclose(fp);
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
    serv_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("bind failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    printf("Listening on UDP port %d (v3, profile=%s, max_window=%u, ack_every=%u), writing to %s\n",
           port, cfg.profile_name, max_window, ack_every_n, output_path);

    RecvSlot *slots = calloc(max_window, sizeof(RecvSlot));
    if (slots == NULL) {
        perror("calloc slots failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    uint8_t rx_buf[MAX_PACKET_V2];
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    bool have_client = false;

    uint32_t expected_seq = 0;
    uint32_t unacked_count = 0;
    uint32_t ooo_count = 0;
    size_t total_bytes = 0;
    bool started = false;
    bool done = false;
    uint64_t last_rx_us = 0;
    struct timespec t_start = {0, 0}, t_end = {0, 0};

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };

    while (!done) {
        int pr = poll(&pfd, 1, POLL_IDLE_MS);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll failed");
            break;
        }

        if (pr == 0) {
            if (unacked_count > 0 && have_client) {
                SackRange ranges[MAX_SACK_RANGES];
                uint8_t nr = build_sack_ranges(slots, max_window, expected_seq, ranges);
                send_sack(sockfd, &client_addr, client_len, expected_seq, ranges, nr);
                unacked_count = 0;
            }
            if (started && (now_us() - last_rx_us) >= IDLE_ABORT_US) {
                fprintf(stderr, "Receiver idle timeout after 20s; aborting transfer\n");
                free(slots);
                fclose(fp);
                close(sockfd);
                return 1;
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

            PacketV2 pkt;
            if (decode_packet_v2(rx_buf, (size_t)n, &pkt) < 0) {
                continue;
            }

            client_addr = src_addr;
            client_len = src_len;
            have_client = true;
            last_rx_us = now_us();

            if (pkt.type == PKT_DATA_V2) {
                if (!started) {
                    clock_gettime(CLOCK_MONOTONIC, &t_start);
                    started = true;
                }

                bool send_sack_now = false;

                if (pkt.seq == expected_seq) {
                    if (pkt.payload_len > 0) {
                        if (fwrite(pkt.payload, 1, pkt.payload_len, fp) != pkt.payload_len) {
                            perror("fwrite failed");
                            free(slots);
                            fclose(fp);
                            close(sockfd);
                            return 1;
                        }
                        total_bytes += pkt.payload_len;
                    }
                    expected_seq++;
                    unacked_count++;
                    ooo_count = 0;

                    while (true) {
                        RecvSlot *slot = &slots[expected_seq % max_window];
                        if (!slot->occupied || slot->seq != expected_seq) {
                            break;
                        }
                        if (slot->len > 0) {
                            if (fwrite(slot->data, 1, slot->len, fp) != slot->len) {
                                perror("fwrite failed");
                                free(slots);
                                fclose(fp);
                                close(sockfd);
                                return 1;
                            }
                            total_bytes += slot->len;
                        }
                        slot->occupied = false;
                        expected_seq++;
                        unacked_count++;
                    }
                } else if (pkt.seq > expected_seq && pkt.seq < expected_seq + max_window) {
                    RecvSlot *slot = &slots[pkt.seq % max_window];
                    if (!slot->occupied || slot->seq != pkt.seq) {
                        slot->occupied = true;
                        slot->seq = pkt.seq;
                        slot->len = pkt.payload_len;
                        if (pkt.payload_len > 0) {
                            memcpy(slot->data, pkt.payload, pkt.payload_len);
                        }
                    }
                    ooo_count++;
                    if (ooo_count <= 3 || (ooo_count % 4) == 0) {
                        send_sack_now = true;
                    }
                } else if (pkt.seq < expected_seq) {
                    send_sack_now = true;
                }

                if (send_sack_now || unacked_count >= ack_every_n) {
                    SackRange ranges[MAX_SACK_RANGES];
                    uint8_t nr = build_sack_ranges(slots, max_window, expected_seq, ranges);
                    send_sack(sockfd, &client_addr, client_len, expected_seq, ranges, nr);
                    unacked_count = 0;
                }
            } else if (pkt.type == PKT_FIN_V2) {
                if (pkt.seq == expected_seq) {
                    fflush(fp);
                    fclose(fp);
                    /* Send 3 FIN-ACKs spaced 2ms apart so a single drop doesn't fail sender */
                    struct timespec ts_gap = {0, 2000000L};
                    for (int k = 0; k < 3; k++) {
                        send_sack(sockfd, &client_addr, client_len, expected_seq + 1, NULL, 0);
                        if (k < 2) {
                            nanosleep(&ts_gap, NULL);
                        }
                    }
                    clock_gettime(CLOCK_MONOTONIC, &t_end);
                    if (!started) {
                        t_start = t_end;
                    }
                    print_summary("UDP-v3 Receiver", total_bytes, elapsed_sec(t_start, t_end));
                    done = true;
                } else {
                    SackRange ranges[MAX_SACK_RANGES];
                    uint8_t nr = build_sack_ranges(slots, max_window, expected_seq, ranges);
                    send_sack(sockfd, &client_addr, client_len, expected_seq, ranges, nr);
                }
            }
        }
    }

    free(slots);
    close(sockfd);
    return 0;
}
