#define _POSIX_C_SOURCE 200809L

#include "udp_reciever.h"
#include "protocol.h"
#include "bench_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT 8086

static void send_ack(int sockfd, const struct sockaddr_in *client_addr,
                     socklen_t addr_len, uint32_t seq) {
    uint8_t ack_buf[HEADER_SIZE];
    ssize_t encoded_len = encode_packet(ack_buf, sizeof(ack_buf),
                                        PKT_ACK, seq, NULL, 0);
    if (encoded_len < 0) {
        fprintf(stderr, "Failed to encode ACK seq=%u\n", seq);
        return;
    }

    ssize_t sent = sendto(sockfd, ack_buf, (size_t)encoded_len, 0,
                          (const struct sockaddr *)client_addr, addr_len);
    if (sent < 0) {
        perror("sendto ACK failed");
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s <output_file> [port]\n", argv[0]);
        return 1;
    }

    const char *output_path = argv[1];
    int port = (argc == 3) ? atoi(argv[2]) : DEFAULT_PORT;
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %d\n", port);
        return 1;
    }

    FILE *fp = fopen(output_path, "wb");
    if (fp == NULL) {
        perror("fopen failed");
        return 1;
    }

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        fclose(fp);
        return 1;
    }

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

    printf("Listening on UDP port %d, writing to %s\n", port, output_path);

    uint8_t rx_buf[MAX_PACKET];
    struct sockaddr_in client_addr;
    socklen_t len;
    uint32_t expected_seq = 0;
    size_t total_bytes = 0;
    bool started = false;
    struct timespec t_start = {0, 0}, t_end = {0, 0};

    while (true) {
        len = sizeof(client_addr);
        ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), 0,
                             (struct sockaddr *)&client_addr, &len);
        if (n < 0) {
            perror("recvfrom failed");
            continue;
        }

        Packet pkt;
        if (decode_packet(rx_buf, (size_t)n, &pkt) < 0) {
            fprintf(stderr, "Ignored malformed packet (%zd bytes)\n", n);
            continue;
        }

        if (pkt.type == PKT_DATA) {
            if (!started) {
                clock_gettime(CLOCK_MONOTONIC, &t_start);
                started = true;
            }
            if (pkt.seq == expected_seq) {
                if (pkt.payload_len > 0) {
                    size_t written = fwrite(pkt.payload, 1, pkt.payload_len, fp);
                    if (written != pkt.payload_len) {
                        perror("fwrite failed");
                        fclose(fp);
                        close(sockfd);
                        return 1;
                    }
                }
                total_bytes += pkt.payload_len;
                expected_seq++;
                send_ack(sockfd, &client_addr, len, pkt.seq);
            } else if (pkt.seq < expected_seq) {
                /* Duplicate packet: re-ACK without re-writing */
                send_ack(sockfd, &client_addr, len, pkt.seq);
            }
        } else if (pkt.type == PKT_FIN) {
            send_ack(sockfd, &client_addr, len, pkt.seq);
            fflush(fp);
            fclose(fp);
            clock_gettime(CLOCK_MONOTONIC, &t_end);
            if (!started) {
                t_start = t_end;
            }
            print_summary("UDP Receiver", total_bytes, elapsed_sec(t_start, t_end));
            break;
        }
    }

    close(sockfd);
    return 0;
}
