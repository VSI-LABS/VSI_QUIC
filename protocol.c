#include "protocol.h"

#include <arpa/inet.h>
#include <string.h>

ssize_t encode_packet(uint8_t *out_buf, size_t out_cap,
                      uint8_t type, uint32_t seq,
                      const uint8_t *payload, size_t payload_len) {
    if (out_buf == NULL || payload_len > MAX_PAYLOAD) {
        return -1;
    }
    size_t total = HEADER_SIZE + payload_len;
    if (total > out_cap) {
        return -1;
    }

    out_buf[0] = type;
    uint32_t net_seq = htonl(seq);
    memcpy(out_buf + 1, &net_seq, sizeof(net_seq));

    if (payload_len > 0 && payload != NULL) {
        memcpy(out_buf + HEADER_SIZE, payload, payload_len);
    }
    return (ssize_t)total;
}

int decode_packet(const uint8_t *raw_buf, size_t raw_len, Packet *pkt) {
    if (raw_buf == NULL || pkt == NULL || raw_len < HEADER_SIZE || raw_len > MAX_PACKET) {
        return -1;
    }

    uint8_t type = raw_buf[0];
    if (type != PKT_DATA && type != PKT_ACK && type != PKT_FIN) {
        return -1;
    }

    uint32_t net_seq = 0;
    memcpy(&net_seq, raw_buf + 1, sizeof(net_seq));

    pkt->type        = type;
    pkt->seq         = ntohl(net_seq);
    pkt->payload_len = raw_len - HEADER_SIZE;
    pkt->payload     = (pkt->payload_len > 0) ? (raw_buf + HEADER_SIZE) : NULL;

    /* ACK and FIN must not carry payload */
    if ((type == PKT_ACK || type == PKT_FIN) && pkt->payload_len != 0) {
        return -1;
    }
    return 0;
}
