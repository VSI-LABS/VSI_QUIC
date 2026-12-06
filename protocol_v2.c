#include "protocol_v2.h"

#include <arpa/inet.h>
#include <string.h>

ssize_t encode_data_v2(uint8_t *out, size_t cap, uint32_t seq,
                       const uint8_t *payload, size_t len) {
    if (out == NULL || len > MAX_PAYLOAD_V2) {
        return -1;
    }
    size_t total = HEADER_SIZE_V2 + len;
    if (total > cap) {
        return -1;
    }

    out[0] = PKT_DATA_V2;
    uint32_t net_seq = htonl(seq);
    memcpy(out + 1, &net_seq, sizeof(net_seq));

    if (len > 0 && payload != NULL) {
        memcpy(out + HEADER_SIZE_V2, payload, len);
    }
    return (ssize_t)total;
}

ssize_t encode_fin_v2(uint8_t *out, size_t cap, uint32_t seq) {
    if (out == NULL || cap < HEADER_SIZE_V2) {
        return -1;
    }
    out[0] = PKT_FIN_V2;
    uint32_t net_seq = htonl(seq);
    memcpy(out + 1, &net_seq, sizeof(net_seq));
    return HEADER_SIZE_V2;
}

ssize_t encode_sack_v2(uint8_t *out, size_t cap, uint32_t cum_ack,
                       const SackRange *ranges, uint8_t num_ranges) {
    if (out == NULL || num_ranges > MAX_SACK_RANGES) {
        return -1;
    }
    if (num_ranges > 0 && ranges == NULL) {
        return -1;
    }
    size_t total = SACK_HEADER_SIZE + (size_t)num_ranges * 8;
    if (total > cap) {
        return -1;
    }

    out[0] = PKT_SACK_V2;
    uint32_t net_cum = htonl(cum_ack);
    memcpy(out + 1, &net_cum, sizeof(net_cum));
    out[5] = num_ranges;

    size_t off = SACK_HEADER_SIZE;
    for (uint8_t i = 0; i < num_ranges; i++) {
        uint32_t net_start = htonl(ranges[i].start);
        uint32_t net_end = htonl(ranges[i].end);
        memcpy(out + off, &net_start, sizeof(net_start));
        memcpy(out + off + 4, &net_end, sizeof(net_end));
        off += 8;
    }
    return (ssize_t)total;
}

int decode_packet_v2(const uint8_t *raw, size_t raw_len, PacketV2 *pkt) {
    if (raw == NULL || pkt == NULL || raw_len < HEADER_SIZE_V2 || raw_len > MAX_PACKET_V2) {
        return -1;
    }

    memset(pkt, 0, sizeof(*pkt));
    uint8_t type = raw[0];
    uint32_t net_seq = 0;
    memcpy(&net_seq, raw + 1, sizeof(net_seq));
    pkt->type = type;
    pkt->seq = ntohl(net_seq);

    if (type == PKT_DATA_V2) {
        pkt->payload_len = raw_len - HEADER_SIZE_V2;
        pkt->payload = (pkt->payload_len > 0) ? (raw + HEADER_SIZE_V2) : NULL;
        return 0;
    }

    if (type == PKT_FIN_V2) {
        if (raw_len != HEADER_SIZE_V2) {
            return -1;
        }
        return 0;
    }

    if (type == PKT_SACK_V2) {
        if (raw_len < SACK_HEADER_SIZE) {
            return -1;
        }
        uint8_t num_ranges = raw[5];
        if (num_ranges > MAX_SACK_RANGES) {
            return -1;
        }
        if (raw_len != SACK_HEADER_SIZE + (size_t)num_ranges * 8) {
            return -1;
        }
        pkt->num_ranges = num_ranges;
        size_t off = SACK_HEADER_SIZE;
        for (uint8_t i = 0; i < num_ranges; i++) {
            uint32_t net_start = 0;
            uint32_t net_end = 0;
            memcpy(&net_start, raw + off, sizeof(net_start));
            memcpy(&net_end, raw + off + 4, sizeof(net_end));
            pkt->ranges[i].start = ntohl(net_start);
            pkt->ranges[i].end = ntohl(net_end);
            off += 8;
        }
        return 0;
    }

    return -1;
}
