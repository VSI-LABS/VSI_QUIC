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

TCP_RUNS=3
ALGS=(newreno cubic bbr)
WINDOWS=(128 256 512 1024)
ACKS=(8 16 32)
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TCP_SEND_BIN="${SCRIPT_DIR}/build/tcp_sender"
UDP_SEND_BIN="${SCRIPT_DIR}/build/udp_sender_v3"

if [[ ! -x "$TCP_SEND_BIN" ]] || [[ ! -x "$UDP_SEND_BIN" ]]; then
    echo "Error: binaries not found in ${SCRIPT_DIR}/build. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$INPUT_FILE" ]]; then
    echo "Error: INPUT_FILE not found: $INPUT_FILE"
    exit 1
fi

TS="$(date +%Y%m%d_%H%M%S)"
CSV_FILE="${SCRIPT_DIR}/congestion_m_exp_${MEDIUM}_${TS}.csv"
echo "run,medium,algo,max_window,ack_every_n,status,bytes,time_ms,mb_per_s,mbps,peak_cwnd,min_rtt_ms,avg_rtt_ms,retransmits" > "$CSV_FILE"

TOTAL=$(( TCP_RUNS + ${#ACKS[@]} * ${#WINDOWS[@]} * ${#ALGS[@]} ))
RUN=0

record_result() {
    local run_id="$1" algo="$2" win="$3" ack_n="$4" rc="$5" out="$6"
    local status="OK"
    if [[ $rc -ne 0 ]]; then
        status="FAIL($rc)"
    fi

    local summary_line stats_line
    summary_line="$(echo "$out" | grep "Transfer complete:" | tail -n 1)"
    stats_line="$(echo "$out" | grep "Stats\]" | tail -n 1)"

    local bytes=0 time_ms=0 mb_s=0 mbps=0
    if [[ -n "$summary_line" ]]; then
        bytes="$(echo "$summary_line" | sed -n 's/.*Transfer complete: \([0-9]*\) bytes.*/\1/p')"
        time_ms="$(echo "$summary_line" | sed -n 's/.* in \([0-9.]*\) ms.*/\1/p')"
        mb_s="$(echo "$summary_line" | sed -n 's/.*(\([0-9.]*\) MB\/s.*/\1/p')"
        mbps="$(echo "$summary_line" | sed -n 's/.*, \([0-9.]*\) Mbps).*/\1/p')"
    fi

    local peak_cwnd=0 min_rtt=0 avg_rtt=0 retx=0
    if [[ -n "$stats_line" ]]; then
        peak_cwnd="$(echo "$stats_line" | sed -n 's/.*peak_cwnd=\([0-9.]*\).*/\1/p')"
        min_rtt="$(echo "$stats_line" | sed -n 's/.*min_rtt=\([0-9.]*\)ms.*/\1/p')"
        avg_rtt="$(echo "$stats_line" | sed -n 's/.*avg_rtt=\([0-9.]*\)ms.*/\1/p')"
        retx="$(echo "$stats_line" | sed -n 's/.*retransmits=\([0-9]*\).*/\1/p')"
    fi

    echo "${run_id},${MEDIUM},${algo},${win},${ack_n},${status},${bytes:-0},${time_ms:-0},${mb_s:-0},${mbps:-0},${peak_cwnd:-0},${min_rtt:-0},${avg_rtt:-0},${retx:-0}" >> "$CSV_FILE"
}

echo "Starting congestion_m_exp sender matrix ($TOTAL runs: $TCP_RUNS TCP + $((TOTAL - TCP_RUNS)) UDP) -> $RECEIVER_IP:$PORT ($MEDIUM)"
echo "CSV output: $CSV_FILE"

for t in $(seq 1 "$TCP_RUNS"); do
    RUN=$((RUN + 1))
    echo ""
    echo "=== [$RUN/$TOTAL] TCP baseline ($t/$TCP_RUNS) ($MEDIUM) ==="
    OUT="$("$TCP_SEND_BIN" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" 2>&1)"
    rc=$?
    echo "$OUT"
    record_result "$RUN" "tcp" "auto" "auto" "$rc" "$OUT"
    if [[ $RUN -lt $TOTAL ]]; then
        sleep "$PAUSE_SEC"
    fi
done

for ack_n in "${ACKS[@]}"; do
    for win in "${WINDOWS[@]}"; do
        for algo in "${ALGS[@]}"; do
            RUN=$((RUN + 1))
            echo ""
            echo "=== [$RUN/$TOTAL] algo=$algo max_window=$win ack_every=$ack_n ($MEDIUM) ==="
            OUT="$("$UDP_SEND_BIN" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" "$algo" "$win" 2>&1)"
            rc=$?
            echo "$OUT"
            record_result "$RUN" "$algo" "$win" "$ack_n" "$rc" "$OUT"
            if [[ $RUN -lt $TOTAL ]]; then
                sleep "$PAUSE_SEC"
            fi
        done
    done
done

echo ""
echo "Matrix complete! Results saved to: $CSV_FILE"
column -t -s',' "$CSV_FILE" 2>/dev/null || cat "$CSV_FILE"
