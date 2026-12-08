#!/usr/bin/env bash
set -u

# ============================
# Editable Receiver Config
# ============================
PORT=8086
OUT_FILE="/home/vithurshan/Documents/quic/exp_out.iso"

TCP_RUNS=3
ALGS=(newreno cubic bbr)
WINDOWS=(128 256 512 1024)
ACKS=(8 16 32)
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TCP_RECV_BIN="${SCRIPT_DIR}/build/tcp_receiver"
UDP_RECV_BIN="${SCRIPT_DIR}/build/udp_receiver_v3"

if [[ ! -x "$TCP_RECV_BIN" ]] || [[ ! -x "$UDP_RECV_BIN" ]]; then
    echo "Error: binaries not found in ${SCRIPT_DIR}/build. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi

TOTAL=$(( TCP_RUNS + ${#ACKS[@]} * ${#WINDOWS[@]} * ${#ALGS[@]} ))
RUN=0

echo "Starting congestion_m_exp receiver matrix ($TOTAL runs: $TCP_RUNS TCP + $((TOTAL - TCP_RUNS)) UDP) on port $PORT"

for t in $(seq 1 "$TCP_RUNS"); do
    RUN=$((RUN + 1))
    echo ""
    echo "[$RUN/$TOTAL] Waiting for: TCP baseline ($t/$TCP_RUNS)"
    "$TCP_RECV_BIN" "$OUT_FILE" "$PORT"
    rc=$?
    if [[ $rc -ne 0 ]]; then
        echo "[$RUN/$TOTAL] Warning: tcp_receiver exited with status $rc"
    fi
done

for ack_n in "${ACKS[@]}"; do
    for win in "${WINDOWS[@]}"; do
        for algo in "${ALGS[@]}"; do
            RUN=$((RUN + 1))
            echo ""
            echo "[$RUN/$TOTAL] Waiting for: algo=$algo max_window=$win ack_every=$ack_n"
            "$UDP_RECV_BIN" "$OUT_FILE" "$PORT" "$win" "$ack_n"
            rc=$?
            if [[ $rc -ne 0 ]]; then
                echo "[$RUN/$TOTAL] Warning: udp_receiver_v3 exited with status $rc"
            fi
        done
    done
done

rm -f "$OUT_FILE"
echo ""
echo "Receiver matrix complete ($TOTAL/$TOTAL runs)."
