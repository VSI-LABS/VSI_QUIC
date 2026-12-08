#define _POSIX_C_SOURCE 200809L

#include "bench_util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT    8086
#define TCP_BUF_SIZE    (512 * 1024)
#define TCP_RCVBUF_SIZE (4 * 1024 * 1024)

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t total = 0;
    while (total < len) {
        ssize_t w = write(fd, buf + total, len - total);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        total += (size_t)w;
    }
    return 0;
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

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket creation failed");
        return 1;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt SO_REUSEADDR failed");
        close(listen_fd);
        return 1;
    }

    int rcvbuf = TCP_RCVBUF_SIZE;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)) < 0) {
        perror("setsockopt SO_RCVBUF failed");
    }

    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons((uint16_t)port);
    serv_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("bind failed");
        close(listen_fd);
        return 1;
    }

    if (listen(listen_fd, 1) < 0) {
        perror("listen failed");
        close(listen_fd);
        return 1;
    }

    printf("Listening on TCP port %d, writing to %s\n", port, output_path);

    int conn_fd = accept(listen_fd, NULL, NULL);
    if (conn_fd < 0) {
        perror("accept failed");
        close(listen_fd);
        return 1;
    }

    struct timeval tv = {20, 0};
    setsockopt(conn_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    int out_fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        perror("open failed");
        close(conn_fd);
        close(listen_fd);
        return 1;
    }

    uint8_t *buf = malloc(TCP_BUF_SIZE);
    if (buf == NULL) {
        perror("malloc failed");
        close(out_fd);
        close(conn_fd);
        close(listen_fd);
        return 1;
    }

    bool started = false;
    struct timespec t_start = {0, 0}, t_end = {0, 0};
    size_t total_bytes = 0;

    while (true) {
        ssize_t n = recv(conn_fd, buf, TCP_BUF_SIZE, 0);
        if (n > 0) {
            if (!started) {
                clock_gettime(CLOCK_MONOTONIC, &t_start);
                started = true;
            }
            if (write_all(out_fd, buf, (size_t)n) < 0) {
                perror("write failed");
                free(buf);
                close(out_fd);
                close(conn_fd);
                close(listen_fd);
                return 1;
            }
            total_bytes += (size_t)n;
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) {
                continue;
            }
            perror("recv failed");
            free(buf);
            close(out_fd);
            close(conn_fd);
            close(listen_fd);
            return 1;
        }
    }

    free(buf);
    close(out_fd);
    close(conn_fd);
    close(listen_fd);

    clock_gettime(CLOCK_MONOTONIC, &t_end);
    if (!started) {
        t_start = t_end;
    }

    print_summary("TCP Receiver", total_bytes, elapsed_sec(t_start, t_end));
    return 0;
}
