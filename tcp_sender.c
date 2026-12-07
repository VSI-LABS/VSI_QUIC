#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "bench_util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TCP_SNDBUF_SIZE (4 * 1024 * 1024)
#define SENDFILE_CHUNK  (4 * 1024 * 1024)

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

    int fd = open(input_path, O_RDONLY);
    if (fd < 0) {
        perror("open failed");
        return 1;
    }
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);

    struct stat st;
    if (fstat(fd, &st) < 0) {
        perror("fstat failed");
        close(fd);
        return 1;
    }
    size_t file_size = (size_t)st.st_size;

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        close(fd);
        return 1;
    }

    int sndbuf = TCP_SNDBUF_SIZE;
    if (setsockopt(sockfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)) < 0) {
        perror("setsockopt SO_SNDBUF failed");
    }

    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, receiver_ip, &serv_addr.sin_addr) <= 0) {
        perror("invalid receiver address");
        close(sockfd);
        close(fd);
        return 1;
    }

    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    if (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("connect failed");
        close(sockfd);
        close(fd);
        return 1;
    }

    off_t offset = 0;
    size_t total_bytes = 0;
    int last_pct = -1;

    while (total_bytes < file_size) {
        size_t remaining = file_size - total_bytes;
        size_t chunk = (remaining < SENDFILE_CHUNK) ? remaining : SENDFILE_CHUNK;

        ssize_t n = sendfile(sockfd, fd, &offset, chunk);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("sendfile failed");
            close(sockfd);
            close(fd);
            return 1;
        }
        if (n == 0) {
            break;
        }

        total_bytes += (size_t)n;
        print_progress("TCP", total_bytes, file_size, &last_pct);
    }

    if (shutdown(sockfd, SHUT_WR) < 0) {
        perror("shutdown failed");
        close(sockfd);
        close(fd);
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

#ifdef TCP_INFO
    struct tcp_info tinfo;
    socklen_t tinfo_len = sizeof(tinfo);
    if (getsockopt(sockfd, IPPROTO_TCP, TCP_INFO, &tinfo, &tinfo_len) == 0) {
        double avg_rtt_ms = (double)tinfo.tcpi_rtt / 1000.0;
        double min_rtt_ms = avg_rtt_ms;
        printf("[TCP Sender Stats] peak_cwnd=%.1f min_rtt=%.2fms avg_rtt=%.2fms retransmits=%u\n",
               (double)tinfo.tcpi_snd_cwnd, min_rtt_ms, avg_rtt_ms,
               tinfo.tcpi_total_retrans);
    }
#endif

    close(fd);
    close(sockfd);
    return 0;
}
