#!/usr/bin/env bash
set -u

# ============================
# Editable Sender Config
# ============================
RECEIVER_IP="192.168.8.160"
PORT=8086
INPUT_FILE="/media/vithurshan/vithu/bn.zip"
MEDIUM="wifi"          # e.g. wifi | ethernet | localhost
PAUSE_SEC=2

ALGS=(newreno cubic bbr)
WINDOWS=(128 256 512 1024)
ACKS=(8 16 32)
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SEND_BIN="${SCRIPT_DIR}/build/udp_sender_v3"

if [[ ! -x "$SEND_BIN" ]]; then
    echo "Error: $SEND_BIN not found. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$INPUT_FILE" ]]; then
    echo "Error: INPUT_FILE not found: $INPUT_FILE"
    exit 1
fi

TS="$(date +%Y%m%d_%H%M%S)"
CSV_FILE="${SCRIPT_DIR}/congestion_m_exp_${MEDIUM}_${TS}.csv"
echo "run,medium,algo,max_window,ack_every_n,status,bytes,time_ms,mb_per_s,mbps,peak_cwnd,min_rtt_ms,avg_rtt_ms,retransmits" > "$CSV_FILE"

TOTAL=$(( ${#ACKS[@]} * ${#WINDOWS[@]} * ${#ALGS[@]} ))
RUN=0

echo "Starting congestion_m_exp sender matrix ($TOTAL runs) -> $RECEIVER_IP:$PORT ($MEDIUM)"
echo "CSV output: $CSV_FILE"

for ack_n in "${ACKS[@]}"; do
    for win in "${WINDOWS[@]}"; do
        for algo in "${ALGS[@]}"; do
            RUN=$((RUN + 1))
            echo ""
            echo "=== [$RUN/$TOTAL] algo=$algo max_window=$win ack_every=$ack_n ($MEDIUM) ==="

            OUT="$("$SEND_BIN" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" "$algo" "$win" 2>&1)"
            rc=$?
            echo "$OUT"

            STATUS="OK"
            if [[ $rc -ne 0 ]]; then
                STATUS="FAIL($rc)"
            fi

            SUMMARY_LINE="$(echo "$OUT" | grep "Transfer complete:" | tail -n 1)"
            STATS_LINE="$(echo "$OUT" | grep "Stats\]" | tail -n 1)"

            BYTES=0; TIME_MS=0; MB_S=0; MBPS=0
            if [[ -n "$SUMMARY_LINE" ]]; then
                BYTES="$(echo "$SUMMARY_LINE" | sed -n 's/.*Transfer complete: \([0-9]*\) bytes.*/\1/p')"
                TIME_MS="$(echo "$SUMMARY_LINE" | sed -n 's/.* in \([0-9.]*\) ms.*/\1/p')"
                MB_S="$(echo "$SUMMARY_LINE" | sed -n 's/.*(\([0-9.]*\) MB\/s.*/\1/p')"
                MBPS="$(echo "$SUMMARY_LINE" | sed -n 's/.*, \([0-9.]*\) Mbps).*/\1/p')"
            fi

            PEAK_CWND=0; MIN_RTT=0; AVG_RTT=0; RETX=0
            if [[ -n "$STATS_LINE" ]]; then
                PEAK_CWND="$(echo "$STATS_LINE" | sed -n 's/.*peak_cwnd=\([0-9.]*\).*/\1/p')"
                MIN_RTT="$(echo "$STATS_LINE" | sed -n 's/.*min_rtt=\([0-9.]*\)ms.*/\1/p')"
                AVG_RTT="$(echo "$STATS_LINE" | sed -n 's/.*avg_rtt=\([0-9.]*\)ms.*/\1/p')"
                RETX="$(echo "$STATS_LINE" | sed -n 's/.*retransmits=\([0-9]*\).*/\1/p')"
            fi

            echo "${RUN},${MEDIUM},${algo},${win},${ack_n},${STATUS},${BYTES:-0},${TIME_MS:-0},${MB_S:-0},${MBPS:-0},${PEAK_CWND:-0},${MIN_RTT:-0},${AVG_RTT:-0},${RETX:-0}" >> "$CSV_FILE"

            if [[ $RUN -lt $TOTAL ]]; then
                sleep "$PAUSE_SEC"
            fi
        done
    done
done

echo ""
echo "Matrix complete! Results saved to: $CSV_FILE"
column -t -s',' "$CSV_FILE" 2>/dev/null || cat "$CSV_FILE"
