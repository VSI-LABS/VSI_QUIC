#ifndef PROTOCOL_V2_H
#define PROTOCOL_V2_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define HEADER_SIZE_V2   5
#define MAX_PAYLOAD_V2   1400
#define MAX_PACKET_V2    (HEADER_SIZE_V2 + MAX_PAYLOAD_V2)

#define WINDOW_SIZE      64
#define MAX_SACK_RANGES  16
#define SACK_HEADER_SIZE 6
#define MAX_SACK_PACKET  (SACK_HEADER_SIZE + MAX_SACK_RANGES * 8)

typedef enum {
    PKT_DATA_V2 = 1,
    PKT_SACK_V2 = 2,
    PKT_FIN_V2  = 3
} PacketTypeV2;

typedef struct {
    uint32_t start;
    uint32_t end;
} SackRange;

typedef struct {
    uint8_t        type;
    uint32_t       seq;          /* DATA/FIN: seq; SACK: cum_ack */
    uint8_t        num_ranges;   /* SACK only */
    SackRange      ranges[MAX_SACK_RANGES];
    size_t         payload_len;  /* DATA only */
    const uint8_t *payload;      /* Zero-copy pointer into rx_buf */
} PacketV2;

ssize_t encode_data_v2(uint8_t *out, size_t cap, uint32_t seq,
                       const uint8_t *payload, size_t len);
ssize_t encode_fin_v2(uint8_t *out, size_t cap, uint32_t seq);
ssize_t encode_sack_v2(uint8_t *out, size_t cap, uint32_t cum_ack,
                       const SackRange *ranges, uint8_t num_ranges);
int     decode_packet_v2(const uint8_t *raw, size_t raw_len, PacketV2 *pkt);

#endif // PROTOCOL_V2_H
