#!/usr/bin/env bash
set -u

usage() {
    cat <<EOF
Usage: $(basename "$0") [ethernet|wifi] [input_file]

Modes:
  ethernet (default)  ip=192.168.9.2,   profile=ethernet, input=/media/vithurshan/vithu/ubu.iso
  wifi                ip=192.168.8.160, profile=wifi,     input=/media/vithurshan/vithu/bn.zip

Environment overrides:
  RECEIVER_IP, PORT, INPUT_FILE, MEDIUM, CONFIG_FILE, PROFILE, ROUNDS, PAUSE_SEC
EOF
}

MODE="${1:-ethernet}"
case "$MODE" in
    -h|--help)
        usage
        exit 0
        ;;
    ethernet|eth)
        MODE="ethernet"
        DEFAULT_IP="192.168.9.2"
        DEFAULT_INPUT="/media/vithurshan/vithu/ubu.iso"
        DEFAULT_MEDIUM="ethernet"
        DEFAULT_PROFILE="ethernet"
        ;;
    wifi)
        DEFAULT_IP="192.168.8.160"
        DEFAULT_INPUT="/media/vithurshan/vithu/bn.zip"
        DEFAULT_MEDIUM="wifi"
        DEFAULT_PROFILE="wifi"
        ;;
    *)
        echo "Error: Unknown mode '$MODE' (expected 'ethernet' or 'wifi')" >&2
        usage >&2
        exit 1
        ;;
esac

# ============================
# Editable tcp vs v3 vs v4 Sender Config
# ============================
RECEIVER_IP="${RECEIVER_IP:-$DEFAULT_IP}"
PORT="${PORT:-8086}"
INPUT_FILE="${2:-${INPUT_FILE:-$DEFAULT_INPUT}}"
MEDIUM="${MEDIUM:-$DEFAULT_MEDIUM}"
CONFIG_FILE="${CONFIG_FILE:-cc_config.json}"
PROFILE="${PROFILE:-$DEFAULT_PROFILE}"
ROUNDS="${ROUNDS:-3}"
PAUSE_SEC="${PAUSE_SEC:-2}"
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TCP_SEND="${SCRIPT_DIR}/build/tcp_sender"
V3_SEND="${SCRIPT_DIR}/build/udp_sender_v3"
V4_SEND="${SCRIPT_DIR}/build/udp_sender_v4"
CFG_PATH="${SCRIPT_DIR}/${CONFIG_FILE}"

if [[ ! -x "$TCP_SEND" ]] || [[ ! -x "$V3_SEND" ]] || [[ ! -x "$V4_SEND" ]]; then
    echo "Error: binaries not found in ${SCRIPT_DIR}/build. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$CFG_PATH" ]]; then
    echo "Error: Config file not found: $CFG_PATH"
    exit 1
fi
if [[ ! -f "$INPUT_FILE" ]]; then
    echo "Error: INPUT_FILE not found: $INPUT_FILE"
    exit 1
fi

TS="$(date +%Y%m%d_%H%M%S)"
CSV_FILE="${SCRIPT_DIR}/v3_v4_tcp_${MEDIUM}_${TS}.csv"
echo "round,version,medium,profile,status,bytes,time_ms,mb_per_s,mbps,hs_rtt_ms,peak_cwnd,min_rtt_ms,avg_rtt_ms,retransmits" > "$CSV_FILE"

record_row() {
    local round="$1" ver="$2" rc="$3" out="$4"
    local status="OK"
    if [[ $rc -ne 0 ]]; then
        status="FAIL($rc)"
    fi

    local hdr_line sum_line stat_line
    hdr_line="$(echo "$out" | grep "conn_id=" | tail -n 1)"
    sum_line="$(echo "$out" | grep "Transfer complete:" | tail -n 1)"
    stat_line="$(echo "$out" | grep "Stats\]" | tail -n 1)"

    local hs_rtt="0"
    if [[ -n "$hdr_line" ]]; then
        hs_rtt="$(echo "$hdr_line" | sed -n 's/.*hs_rtt=\([0-9.]*\)ms.*/\1/p')"
    fi

    local bytes=0 time_ms=0 mb_s=0 mbps=0
    if [[ -n "$sum_line" ]]; then
        bytes="$(echo "$sum_line" | sed -n 's/.*Transfer complete: \([0-9]*\) bytes.*/\1/p')"
        time_ms="$(echo "$sum_line" | sed -n 's/.* in \([0-9.]*\) ms.*/\1/p')"
        mb_s="$(echo "$sum_line" | sed -n 's/.*(\([0-9.]*\) MB\/s.*/\1/p')"
        mbps="$(echo "$sum_line" | sed -n 's/.*, \([0-9.]*\) Mbps).*/\1/p')"
    fi

    local peak_cwnd=0 min_rtt=0 avg_rtt=0 retx=0
    if [[ -n "$stat_line" ]]; then
        peak_cwnd="$(echo "$stat_line" | sed -n 's/.*peak_cwnd=\([0-9.]*\).*/\1/p')"
        min_rtt="$(echo "$stat_line" | sed -n 's/.*min_rtt=\([0-9.]*\)ms.*/\1/p')"
        avg_rtt="$(echo "$stat_line" | sed -n 's/.*avg_rtt=\([0-9.]*\)ms.*/\1/p')"
        retx="$(echo "$stat_line" | sed -n 's/.*retransmits=\([0-9]*\).*/\1/p')"
    fi

    echo "${round},${ver},${MEDIUM},${PROFILE},${status},${bytes:-0},${time_ms:-0},${mb_s:-0},${mbps:-0},${hs_rtt:-0},${peak_cwnd:-0},${min_rtt:-0},${avg_rtt:-0},${retx:-0}" >> "$CSV_FILE"
}

TOTAL=$(( ROUNDS * 3 ))
RUN=0

echo "Starting 1-to-1 tcp vs v3 vs v4 comparison -> $RECEIVER_IP:$PORT (mode=$MODE, medium=$MEDIUM, profile=$PROFILE, input=$INPUT_FILE, rounds=$ROUNDS)"
echo "CSV output: $CSV_FILE"

for r in $(seq 1 "$ROUNDS"); do
    RUN=$((RUN + 1))
    echo ""
    echo "=== [$RUN/$TOTAL] Round $r/$ROUNDS: tcp ($MEDIUM) ==="
    OUT="$("$TCP_SEND" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" 2>&1)"
    rc=$?
    echo "$OUT"
    record_row "$r" "tcp" "$rc" "$OUT"
    sleep "$PAUSE_SEC"

    RUN=$((RUN + 1))
    echo ""
    echo "=== [$RUN/$TOTAL] Round $r/$ROUNDS: v3 ($MEDIUM, profile=$PROFILE) ==="
    OUT="$("$V3_SEND" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" --config "$CFG_PATH" --profile "$PROFILE" 2>&1)"
    rc=$?
    echo "$OUT"
    record_row "$r" "v3" "$rc" "$OUT"
    sleep "$PAUSE_SEC"

    RUN=$((RUN + 1))
    echo ""
    echo "=== [$RUN/$TOTAL] Round $r/$ROUNDS: v4 1-to-1 ($MEDIUM, profile=$PROFILE) ==="
    OUT="$("$V4_SEND" "$RECEIVER_IP" "$PORT" "$INPUT_FILE" --config "$CFG_PATH" --profile "$PROFILE" 2>&1)"
    rc=$?
    echo "$OUT"
    record_row "$r" "v4" "$rc" "$OUT"
    if [[ $RUN -lt $TOTAL ]]; then
        sleep "$PAUSE_SEC"
    fi
done

echo ""
echo "Comparison complete! Results saved to: $CSV_FILE"
column -t -s',' "$CSV_FILE" 2>/dev/null || cat "$CSV_FILE"

echo ""
echo "=== Summary (Mean across OK runs) ==="
awk -F',' '
NR > 1 && $5 == "OK" {
    n[$2]++; mbps[$2]+=$9; rtt[$2]+=$13; retx[$2]+=$14; hs[$2]+=$10;
}
END {
    split("tcp v3 v4", order, " ");
    for (i = 1; i <= 3; i++) {
        v = order[i];
        if (n[v] > 0) {
            printf "  %-3s (%d OK): avg_mbps=%.2f Mbps | avg_rtt=%.2f ms | avg_retx=%.1f | avg_hs_rtt=%.2f ms\n",
                   v, n[v], mbps[v]/n[v], rtt[v]/n[v], retx[v]/n[v], hs[v]/n[v];
        }
    }
    if (n["v3"] > 0 && n["v4"] > 0) {
        m3 = mbps["v3"] / n["v3"];
        m4 = mbps["v4"] / n["v4"];
        printf "  Delta (v4 vs v3):  %+.2f%%\n", ((m4 - m3) / m3) * 100.0;
    }
    if (n["tcp"] > 0 && n["v4"] > 0) {
        mt = mbps["tcp"] / n["tcp"];
        m4 = mbps["v4"] / n["v4"];
        printf "  Delta (v4 vs tcp): %+.2f%%\n", ((m4 - mt) / mt) * 100.0;
    }
    if (n["tcp"] > 0 && n["v3"] > 0) {
        mt = mbps["tcp"] / n["tcp"];
        m3 = mbps["v3"] / n["v3"];
        printf "  Delta (v3 vs tcp): %+.2f%%\n", ((m3 - mt) / mt) * 100.0;
    }
}
' "$CSV_FILE"
