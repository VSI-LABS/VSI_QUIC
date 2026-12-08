# Pending Implementation Plan (Deferred Features)

Items intentionally deferred from the Connection ID & Session Handshake phase to be implemented later:

## 1. Path Validation (`PATH_CHALLENGE` / `PATH_RESPONSE` — RFC 9000 §8.2)
- **Purpose:** Prevent IP-spoofing / traffic-hijacking attacks during Connection Migration.
- **Planned Behavior:**
  - When a packet with an existing `conn_id` arrives from a new `(src_ip, src_port)`, the receiver keeps the old path active and sends an 8-byte random `PATH_CHALLENGE` token to the new address.
  - Only after the sender echoes the matching `PATH_RESPONSE` token does the receiver switch `client_addr` to the new path.

## 2. 3× Anti-Amplification Limit (RFC 9000 §8.1)
- **Purpose:** Prevent UDP DDoS reflection/amplification before the client's source IP is verified.
- **Planned Behavior:**
  - While a session is in `HANDSHAKING` (before receiving the client's first valid `DATA` or `PATH_RESPONSE`), track `bytes_received_unverified` and `bytes_sent_unverified`.
  - Refuse to send more than `3 * bytes_received_unverified` to an unverified peer address.
