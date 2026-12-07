#!/usr/bin/env bash
set -u

# ============================
# Editable Receiver Config
# ============================
PORT=8086
OUT_FILE="/tmp/exp_out.bin"

ALGS=(newreno cubic bbr)
WINDOWS=(128 256 512 1024)
ACKS=(8 16 32)
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RECV_BIN="${SCRIPT_DIR}/build/udp_receiver_v3"

if [[ ! -x "$RECV_BIN" ]]; then
    echo "Error: $RECV_BIN not found. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi

TOTAL=$(( ${#ACKS[@]} * ${#WINDOWS[@]} * ${#ALGS[@]} ))
RUN=0

echo "Starting congestion_m_exp receiver matrix ($TOTAL runs) on UDP port $PORT"

for ack_n in "${ACKS[@]}"; do
    for win in "${WINDOWS[@]}"; do
        for algo in "${ALGS[@]}"; do
            RUN=$((RUN + 1))
            echo ""
            echo "[$RUN/$TOTAL] Waiting for: algo=$algo max_window=$win ack_every=$ack_n"
            "$RECV_BIN" "$OUT_FILE" "$PORT" "$win" "$ack_n"
            rc=$?
            if [[ $rc -ne 0 ]]; then
                echo "[$RUN/$TOTAL] Warning: receiver exited with status $rc"
            fi
        done
    done
done

rm -f "$OUT_FILE"
echo ""
echo "Receiver matrix complete ($TOTAL/$TOTAL runs)."
