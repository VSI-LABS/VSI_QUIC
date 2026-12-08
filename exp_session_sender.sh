#!/usr/bin/env bash
set -u

# ============================
# Editable Session Sender Config
# ============================
RECEIVER_IP="${RECEIVER_IP:-192.168.8.160}"
PORT="${PORT:-8086}"
MEDIUM="${MEDIUM:-wifi}"             # wifi | ethernet | localhost
CONFIG_FILE="${CONFIG_FILE:-cc_config.json}"
PROFILE="${PROFILE:-wifi}"           # wifi | ethernet | low_latency
PAUSE_SEC="${PAUSE_SEC:-3}"

# One or more files (assigned round-robin across concurrent senders)
INPUT_FILES=(
    "${INPUT_FILE:-/media/vithurshan/vithu/bn.zip}"
)

# Number of concurrent sessions to test in each round
CONCURRENCY_LEVELS=(${CONCURRENCY:-1 2 4 8})
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SEND_BIN="${SCRIPT_DIR}/build/udp_sender_v3"
CFG_PATH="${SCRIPT_DIR}/${CONFIG_FILE}"

if [[ ! -x "$SEND_BIN" ]]; then
    echo "Error: $SEND_BIN not found. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$CFG_PATH" ]]; then
    echo "Error: Config file not found: $CFG_PATH"
    exit 1
fi
for f in "${INPUT_FILES[@]}"; do
    if [[ ! -f "$f" ]]; then
        echo "Error: Input file not found: $f"
        exit 1
    fi
done

TS="$(date +%Y%m%d_%H%M%S)"
CSV_FILE="${SCRIPT_DIR}/session_exp_${MEDIUM}_${TS}.csv"
echo "concurrency,session_idx,row_type,medium,profile,conn_id,status,bytes,time_ms,mb_per_s,mbps,hs_rtt_ms,peak_cwnd,min_rtt_ms,avg_rtt_ms,retransmits" > "$CSV_FILE"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "Starting session_exp -> $RECEIVER_IP:$PORT (medium=$MEDIUM, profile=$PROFILE)"
echo "CSV output: $CSV_FILE"

for n_conc in "${CONCURRENCY_LEVELS[@]}"; do
    echo ""
    echo "=== Concurrency N=$n_conc ($MEDIUM, profile=$PROFILE) ==="

    PIDS=()
    LOGS=()
    T_WALL_START="$(date +%s%N)"

    for (( idx=1; idx<=n_conc; idx++ )); do
        f_idx=$(( (idx - 1) % ${#INPUT_FILES[@]} ))
        f_path="${INPUT_FILES[$f_idx]}"
        log_file="${TMP_DIR}/n${n_conc}_s${idx}.log"
        LOGS+=("$log_file")

        "$SEND_BIN" "$RECEIVER_IP" "$PORT" "$f_path" --config "$CFG_PATH" --profile "$PROFILE" > "$log_file" 2>&1 &
        PIDS+=($!)
    done

    RCS=()
    for pid in "${PIDS[@]}"; do
        wait "$pid"
        RCS+=($?)
    done

    T_WALL_END="$(date +%s%N)"
    WALL_MS="$(awk -v s="$T_WALL_START" -v e="$T_WALL_END" 'BEGIN { printf "%.2f", (e - s) / 1000000.0 }')"

    TOTAL_BYTES=0
    OK_COUNT=0
    SUM_RETX=0

    for (( idx=1; idx<=n_conc; idx++ )); do
        log_file="${LOGS[$((idx - 1))]}"
        rc="${RCS[$((idx - 1))]}"
        out="$(cat "$log_file")"

        status="OK"
        if [[ $rc -ne 0 ]]; then
            status="FAIL($rc)"
        else
            OK_COUNT=$((OK_COUNT + 1))
        fi

        hdr_line="$(echo "$out" | grep "conn_id=" | tail -n 1)"
        sum_line="$(echo "$out" | grep "Transfer complete:" | tail -n 1)"
        stat_line="$(echo "$out" | grep "Stats\]" | tail -n 1)"

        conn_id="-" hs_rtt="0"
        if [[ -n "$hdr_line" ]]; then
            conn_id="$(echo "$hdr_line" | sed -n 's/.*conn_id=\([0-9a-fA-F]*\).*/\1/p')"
            hs_rtt="$(echo "$hdr_line" | sed -n 's/.*hs_rtt=\([0-9.]*\)ms.*/\1/p')"
        fi

        bytes=0 time_ms=0 mb_s=0 mbps=0
        if [[ -n "$sum_line" ]]; then
            bytes="$(echo "$sum_line" | sed -n 's/.*Transfer complete: \([0-9]*\) bytes.*/\1/p')"
            time_ms="$(echo "$sum_line" | sed -n 's/.* in \([0-9.]*\) ms.*/\1/p')"
            mb_s="$(echo "$sum_line" | sed -n 's/.*(\([0-9.]*\) MB\/s.*/\1/p')"
            mbps="$(echo "$sum_line" | sed -n 's/.*, \([0-9.]*\) Mbps).*/\1/p')"
        fi

        peak_cwnd=0 min_rtt=0 avg_rtt=0 retx=0
        if [[ -n "$stat_line" ]]; then
            peak_cwnd="$(echo "$stat_line" | sed -n 's/.*peak_cwnd=\([0-9.]*\).*/\1/p')"
            min_rtt="$(echo "$stat_line" | sed -n 's/.*min_rtt=\([0-9.]*\)ms.*/\1/p')"
            avg_rtt="$(echo "$stat_line" | sed -n 's/.*avg_rtt=\([0-9.]*\)ms.*/\1/p')"
            retx="$(echo "$stat_line" | sed -n 's/.*retransmits=\([0-9]*\).*/\1/p')"
        fi

        TOTAL_BYTES=$((TOTAL_BYTES + ${bytes:-0}))
        SUM_RETX=$((SUM_RETX + ${retx:-0}))

        echo "  [Session $idx/$n_conc] cid=$conn_id status=$status ${mbps:-0} Mbps (time=${time_ms:-0}ms, avg_rtt=${avg_rtt:-0}ms, retx=${retx:-0})"
        echo "${n_conc},${idx},SESSION,${MEDIUM},${PROFILE},${conn_id},${status},${bytes:-0},${time_ms:-0},${mb_s:-0},${mbps:-0},${hs_rtt:-0},${peak_cwnd:-0},${min_rtt:-0},${avg_rtt:-0},${retx:-0}" >> "$CSV_FILE"
    done

    AGG_MB_S="$(awk -v b="$TOTAL_BYTES" -v ms="$WALL_MS" 'BEGIN { if (ms <= 0) ms=0.001; printf "%.2f", (b / 1048576.0) / (ms / 1000.0) }')"
    AGG_MBPS="$(awk -v b="$TOTAL_BYTES" -v ms="$WALL_MS" 'BEGIN { if (ms <= 0) ms=0.001; printf "%.2f", (b * 8.0) / (ms * 1000.0) }')"
    AGG_STATUS="${OK_COUNT}/${n_conc}_OK"

    echo "  => AGGREGATE (N=$n_conc): $AGG_STATUS | $TOTAL_BYTES bytes in ${WALL_MS}ms | ${AGG_MB_S} MB/s (${AGG_MBPS} Mbps) | total_retx=$SUM_RETX"
    echo "${n_conc},ALL,AGGREGATE,${MEDIUM},${PROFILE},-,${AGG_STATUS},${TOTAL_BYTES},${WALL_MS},${AGG_MB_S},${AGG_MBPS},-,-,-,-,${SUM_RETX}" >> "$CSV_FILE"

    sleep "$PAUSE_SEC"
done

echo ""
echo "Session experiment complete! Results saved to: $CSV_FILE"
column -t -s',' "$CSV_FILE" 2>/dev/null || cat "$CSV_FILE"
