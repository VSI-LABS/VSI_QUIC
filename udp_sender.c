#define _POSIX_C_SOURCE 200809L

#include "udp_sender.h"
#include "protocol.h"
#include "bench_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_RETRIES 10

static int send_and_wait_ack(int sockfd, const struct sockaddr_in *serv_addr,
                             uint8_t type, uint32_t seq,
                             const uint8_t *payload, size_t payload_len) {
    uint8_t tx_buf[MAX_PACKET];
    ssize_t encoded_len = encode_packet(tx_buf, sizeof(tx_buf),
                                        type, seq, payload, payload_len);
    if (encoded_len < 0) {
        fprintf(stderr, "Failed to encode packet seq=%u\n", seq);
        return -1;
    }

    uint8_t rx_buf[MAX_PACKET];
    for (int attempt = 1; attempt <= MAX_RETRIES; attempt++) {
        ssize_t sent = sendto(sockfd, tx_buf, (size_t)encoded_len, 0,
                              (const struct sockaddr *)serv_addr, sizeof(*serv_addr));
        if (sent < 0) {
            perror("sendto failed");
            return -1;
        }

        while (1) {
            ssize_t n = recvfrom(sockfd, rx_buf, sizeof(rx_buf), 0, NULL, NULL);
            if (n < 0) {
                printf("Timeout waiting for ACK seq=%u (attempt %d/%d)\n",
                       seq, attempt, MAX_RETRIES);
                break;
            }

            Packet ack_pkt;
            if (decode_packet(rx_buf, (size_t)n, &ack_pkt) == 0 &&
                ack_pkt.type == PKT_ACK && ack_pkt.seq == seq) {
                return 0;
            }
            /* Stale or malformed packet: keep waiting within the timeout window */
        }
    }

    fprintf(stderr, "Failed to receive ACK for seq=%u after %d attempts\n",
            seq, MAX_RETRIES);
    return -1;
}

int main(int argc, char *argv[]) {
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <receiver_ip> <port> <input_file>\n", argv[0]);
        return 1;
    }

    const char *receiver_ip = argv[1];
    int port = atoi(argv[2]);
    const char *input_path = argv[3];

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %s\n", argv[2]);
        return 1;
    }

    FILE *fp = fopen(input_path, "rb");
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

    struct timeval tv = {1, 0};
    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        perror("setsockopt SO_RCVTIMEO failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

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

    struct stat st;
    if (fstat(fileno(fp), &st) < 0) {
        perror("fstat failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }
    size_t file_size = (size_t)st.st_size;

    uint8_t chunk[MAX_PAYLOAD];
    uint32_t seq = 0;
    size_t total_bytes = 0;
    size_t bytes_read = 0;
    int last_pct = -1;

    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    while ((bytes_read = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (send_and_wait_ack(sockfd, &serv_addr, PKT_DATA, seq, chunk, bytes_read) < 0) {
            close(sockfd);
            fclose(fp);
            return 1;
        }
        total_bytes += bytes_read;
        seq++;
        print_progress("UDP", total_bytes, file_size, &last_pct);
    }

    if (ferror(fp)) {
        perror("fread failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    if (send_and_wait_ack(sockfd, &serv_addr, PKT_FIN, seq, NULL, 0) < 0) {
        close(sockfd);
        fclose(fp);
        return 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &t_end);
    if (last_pct >= 0) {
        printf("\n");
    }
    print_summary("UDP Sender", total_bytes, elapsed_sec(t_start, t_end));
    fclose(fp);
    close(sockfd);
    return 0;
}
