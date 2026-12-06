#define _POSIX_C_SOURCE 200809L

#include "bench_util.h"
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define UDP_BUF_SIZE     (1024 * 1024)
#define RETX_TIMEOUT_MS  200
#define MAX_SLOT_RETRIES 25
#define FIN_MAX_RETRIES  10

typedef enum {
    SLOT_EMPTY = 0,
    SLOT_IN_FLIGHT = 1,
    SLOT_ACKED = 2
} SlotState;

typedef struct {
    SlotState state;
    uint32_t  seq;
    size_t    len;
    uint64_t  sent_ms;
    int       retries;
    uint8_t   data[MAX_PAYLOAD_V2];
} SendSlot;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static int send_slot_packet(int sockfd, const struct sockaddr_in *serv_addr,
                            const SendSlot *slot) {
    uint8_t tx_buf[MAX_PACKET_V2];
    ssize_t encoded = encode_data_v2(tx_buf, sizeof(tx_buf),
                                     slot->seq, slot->data, slot->len);
    if (encoded < 0) {
        return -1;
    }
    ssize_t sent = sendto(sockfd, tx_buf, (size_t)encoded, 0,
                          (const struct sockaddr *)serv_addr, sizeof(*serv_addr));
    return (sent < 0) ? -1 : 0;
}

static int send_fin_and_wait(int sockfd, const struct sockaddr_in *serv_addr,
                             uint32_t fin_seq) {
    uint8_t fin_buf[HEADER_SIZE_V2];
    ssize_t fin_len = encode_fin_v2(fin_buf, sizeof(fin_buf), fin_seq);
    if (fin_len < 0) {
        return -1;
    }

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    uint8_t rx_buf[MAX_PACKET_V2];

    for (int attempt = 1; attempt <= FIN_MAX_RETRIES; attempt++) {
        if (sendto(sockfd, fin_buf, (size_t)fin_len, 0,
                   (const struct sockaddr *)serv_addr, sizeof(*serv_addr)) < 0) {
            perror("sendto FIN failed");
            return -1;
        }

        uint64_t deadline = now_ms() + RETX_TIMEOUT_MS;
        while (true) {
            uint64_t t = now_ms();
            if (t >= deadline) {
                break;
            }
            int pr = poll(&pfd, 1, (int)(deadline - t));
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
            PacketV2 pkt;
            if (decode_packet_v2(rx_buf, (size_t)n, &pkt) == 0 &&
                pkt.type == PKT_SACK_V2 && pkt.seq >= fin_seq + 1) {
                return 0;
            }
        }
    }

    fprintf(stderr, "Failed to receive FIN ACK for seq=%u\n", fin_seq);
    return -1;
}

int main(int argc, char *argv[]) {
    if (argc != 4 && argc != 5) {
        fprintf(stderr, "Usage: %s <receiver_ip> <port> <input_file> [window_size]\n", argv[0]);
        return 1;
    }

    const char *receiver_ip = argv[1];
    int port = atoi(argv[2]);
    const char *input_path = argv[3];
    int win_arg = (argc == 5) ? atoi(argv[4]) : WINDOW_SIZE;

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %s\n", argv[2]);
        return 1;
    }
    if (win_arg <= 0 || win_arg > 4096) {
        fprintf(stderr, "Invalid window_size (1..4096): %d\n", win_arg);
        return 1;
    }
    uint32_t window_size = (uint32_t)win_arg;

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

    int buf_sz = UDP_BUF_SIZE;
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

    SendSlot *slots = calloc(window_size, sizeof(SendSlot));
    if (slots == NULL) {
        perror("calloc slots failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    printf("[UDP-v2] Window size: %u\n", window_size);

    uint32_t base = 0;
    uint32_t next_seq = 0;
    bool eof_reached = false;
    size_t total_bytes = 0;
    size_t acked_bytes = 0;
    int last_pct = -1;

    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    struct pollfd pfd = { .fd = sockfd, .events = POLLIN };
    uint8_t rx_buf[MAX_PACKET_V2];

    while (!eof_reached || base < next_seq) {
        /* 1. Fill sliding window */
        while (!eof_reached && (next_seq - base) < window_size) {
            SendSlot *slot = &slots[next_seq % window_size];
            size_t bytes_read = fread(slot->data, 1, MAX_PAYLOAD_V2, fp);
            if (bytes_read > 0) {
                slot->state = SLOT_IN_FLIGHT;
                slot->seq = next_seq;
                slot->len = bytes_read;
                slot->sent_ms = now_ms();
                slot->retries = 0;

                if (send_slot_packet(sockfd, &serv_addr, slot) < 0) {
                    perror("sendto failed");
                    free(slots);
                    close(sockfd);
                    fclose(fp);
                    return 1;
                }
                total_bytes += bytes_read;
                next_seq++;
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

        /* 2. Poll for incoming SACKs */
        int timeout_ms = (eof_reached || (next_seq - base) >= window_size) ? 10 : 0;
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

                PacketV2 pkt;
                if (decode_packet_v2(rx_buf, (size_t)n, &pkt) < 0 ||
                    pkt.type != PKT_SACK_V2) {
                    continue;
                }

                /* Cumulative ACK: advance base up to min(cum_ack, next_seq) */
                uint32_t cum_target = (pkt.seq < next_seq) ? pkt.seq : next_seq;
                while (base < cum_target) {
                    SendSlot *slot = &slots[base % window_size];
                    if (slot->state != SLOT_EMPTY) {
                        acked_bytes += slot->len;
                        slot->state = SLOT_EMPTY;
                    }
                    base++;
                }

                /* Selective ACK ranges above base */
                for (uint8_t r = 0; r < pkt.num_ranges; r++) {
                    uint32_t start = pkt.ranges[r].start;
                    uint32_t end = pkt.ranges[r].end;
                    if (start > end || next_seq == 0) {
                        continue;
                    }
                    if (start < base) {
                        start = base;
                    }
                    if (end >= next_seq) {
                        end = next_seq - 1;
                    }
                    for (uint32_t s = start; s <= end; s++) {
                        SendSlot *slot = &slots[s % window_size];
                        if (slot->state == SLOT_IN_FLIGHT && slot->seq == s) {
                            slot->state = SLOT_ACKED;
                        }
                    }
                }

                /* Slide base past any leading SLOT_ACKED slots */
                while (base < next_seq) {
                    SendSlot *slot = &slots[base % window_size];
                    if (slot->state != SLOT_ACKED) {
                        break;
                    }
                    acked_bytes += slot->len;
                    slot->state = SLOT_EMPTY;
                    base++;
                }

                print_progress("UDP-v2", acked_bytes, file_size, &last_pct);
            }
        }

        /* 3. Per-slot timeout retransmission */
        uint64_t t = now_ms();
        for (uint32_t s = base; s < next_seq; s++) {
            SendSlot *slot = &slots[s % window_size];
            if (slot->state == SLOT_IN_FLIGHT && (t - slot->sent_ms) >= RETX_TIMEOUT_MS) {
                slot->retries++;
                if (slot->retries > MAX_SLOT_RETRIES) {
                    fprintf(stderr, "\nMax retries exceeded for seq=%u\n", slot->seq);
                    free(slots);
                    close(sockfd);
                    fclose(fp);
                    return 1;
                }
                if (send_slot_packet(sockfd, &serv_addr, slot) < 0) {
                    perror("sendto retransmit failed");
                    free(slots);
                    close(sockfd);
                    fclose(fp);
                    return 1;
                }
                slot->sent_ms = t;
            }
        }
    }

    if (send_fin_and_wait(sockfd, &serv_addr, next_seq) < 0) {
        free(slots);
        close(sockfd);
        fclose(fp);
        return 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &t_end);
    if (last_pct >= 0) {
        printf("\n");
    }
    print_summary("UDP-v2 Sender", total_bytes, elapsed_sec(t_start, t_end));

    free(slots);
    fclose(fp);
    close(sockfd);
    return 0;
}
