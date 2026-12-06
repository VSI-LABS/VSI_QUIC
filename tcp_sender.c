#define _POSIX_C_SOURCE 200809L

#include "bench_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TCP_BUF_SIZE 65536

static int send_all(int sockfd, const uint8_t *buf, size_t len) {
    size_t total = 0;
    while (total < len) {
        ssize_t n = send(sockfd, buf + total, len - total, 0);
        if (n <= 0) {
            return -1;
        }
        total += (size_t)n;
    }
    return 0;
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

    struct stat st;
    if (fstat(fileno(fp), &st) < 0) {
        perror("fstat failed");
        fclose(fp);
        return 1;
    }
    size_t file_size = (size_t)st.st_size;

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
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

    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    if (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("connect failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    uint8_t buf[TCP_BUF_SIZE];
    size_t total_bytes = 0;
    size_t bytes_read = 0;
    int last_pct = -1;

    while ((bytes_read = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (send_all(sockfd, buf, bytes_read) < 0) {
            perror("send failed");
            close(sockfd);
            fclose(fp);
            return 1;
        }
        total_bytes += bytes_read;
        print_progress("TCP", total_bytes, file_size, &last_pct);
    }

    if (ferror(fp)) {
        perror("fread failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    if (shutdown(sockfd, SHUT_WR) < 0) {
        perror("shutdown failed");
        close(sockfd);
        fclose(fp);
        return 1;
    }

    /* Wait until receiver closes connection so timing reflects true end-to-end delivery */
    uint8_t dummy;
    while (recv(sockfd, &dummy, 1, 0) > 0) {
    }

    clock_gettime(CLOCK_MONOTONIC, &t_end);

    if (last_pct >= 0) {
        printf("\n");
    }
    print_summary("TCP Sender", total_bytes, elapsed_sec(t_start, t_end));

    fclose(fp);
    close(sockfd);
    return 0;
}
