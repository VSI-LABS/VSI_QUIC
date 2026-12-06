#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define HEADER_SIZE 5
#define MAX_PAYLOAD 1024
#define MAX_PACKET  (HEADER_SIZE + MAX_PAYLOAD)

typedef enum {
    PKT_DATA = 1,
    PKT_ACK  = 2,
    PKT_FIN  = 3
} PacketType;

/* Zero-copy view of a parsed packet.
 * NOTE: `payload` points into the caller's receive buffer and is valid
 *       only until that buffer is overwritten by the next recvfrom().
 */
typedef struct {
    uint8_t        type;
    uint32_t       seq;
    size_t         payload_len;
    const uint8_t *payload;
} Packet;

/* Serializes a packet into `out_buf` (must be at least HEADER_SIZE + payload_len).
 * Returns total encoded bytes, or -1 on error.
 */
ssize_t encode_packet(uint8_t *out_buf, size_t out_cap,
                      uint8_t type, uint32_t seq,
                      const uint8_t *payload, size_t payload_len);

/* Parses `raw_buf` of length `raw_len` into `pkt` (zero-copy).
 * Returns 0 on success, -1 if packet is malformed/too short.
 */
int decode_packet(const uint8_t *raw_buf, size_t raw_len, Packet *pkt);

#endif // PROTOCOL_H
