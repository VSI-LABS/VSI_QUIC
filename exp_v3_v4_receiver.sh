#!/usr/bin/env bash
set -u

usage() {
    cat <<EOF
Usage: $(basename "$0") [ethernet|wifi] [out_file]

Modes:
  ethernet (default)  profile=ethernet, out=/home/vithurshan/Documents/quic/exp_out.iso
  wifi                profile=wifi,     out=/home/vithurshan/Documents/quic/exp_out.zip

Environment overrides:
  PORT, OUT_FILE, CONFIG_FILE, PROFILE, ROUNDS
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
        DEFAULT_PROFILE="ethernet"
        DEFAULT_OUT_FILE="/home/vithurshan/Documents/quic/exp_out.iso"
        ;;
    wifi)
        DEFAULT_PROFILE="wifi"
        DEFAULT_OUT_FILE="/home/vithurshan/Documents/quic/exp_out.zip"
        ;;
    *)
        echo "Error: Unknown mode '$MODE' (expected 'ethernet' or 'wifi')" >&2
        usage >&2
        exit 1
        ;;
esac

# ============================
# Editable tcp vs v3 vs v4 Receiver Config
# ============================
PORT="${PORT:-8086}"
OUT_FILE="${2:-${OUT_FILE:-$DEFAULT_OUT_FILE}}"
CONFIG_FILE="${CONFIG_FILE:-cc_config.json}"
PROFILE="${PROFILE:-$DEFAULT_PROFILE}"
ROUNDS="${ROUNDS:-3}"
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TCP_RECV="${SCRIPT_DIR}/build/tcp_receiver"
V3_RECV="${SCRIPT_DIR}/build/udp_receiver_v3"
V4_RECV="${SCRIPT_DIR}/build/udp_receiver_v4"
CFG_PATH="${SCRIPT_DIR}/${CONFIG_FILE}"

if [[ ! -x "$TCP_RECV" ]] || [[ ! -x "$V3_RECV" ]] || [[ ! -x "$V4_RECV" ]]; then
    echo "Error: binaries not found in ${SCRIPT_DIR}/build. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$CFG_PATH" ]]; then
    echo "Error: Config file not found: $CFG_PATH"
    exit 1
fi

TOTAL=$(( ROUNDS * 3 ))
RUN=0

echo "Starting 1-to-1 tcp vs v3 vs v4 receiver ($ROUNDS rounds = $TOTAL runs, mode=$MODE, port=$PORT, profile=$PROFILE, out=$OUT_FILE)"

for r in $(seq 1 "$ROUNDS"); do
    RUN=$((RUN + 1))
    echo ""
    echo "[$RUN/$TOTAL] Round $r/$ROUNDS: Waiting for tcp"
    "$TCP_RECV" "$OUT_FILE" "$PORT"
    rc=$?
    if [[ $rc -ne 0 ]]; then
        echo "[$RUN/$TOTAL] Warning: tcp_receiver exited with status $rc"
    fi

    RUN=$((RUN + 1))
    echo ""
    echo "[$RUN/$TOTAL] Round $r/$ROUNDS: Waiting for v3 (profile=$PROFILE)"
    "$V3_RECV" "$OUT_FILE" "$PORT" --config "$CFG_PATH" --profile "$PROFILE"
    rc=$?
    if [[ $rc -ne 0 ]]; then
        echo "[$RUN/$TOTAL] Warning: udp_receiver_v3 exited with status $rc"
    fi

    RUN=$((RUN + 1))
    echo ""
    echo "[$RUN/$TOTAL] Round $r/$ROUNDS: Waiting for v4 1-to-1 (profile=$PROFILE)"
    "$V4_RECV" "$OUT_FILE" "$PORT" --config "$CFG_PATH" --profile "$PROFILE"
    rc=$?
    if [[ $rc -ne 0 ]]; then
        echo "[$RUN/$TOTAL] Warning: udp_receiver_v4 exited with status $rc"
    fi
done

rm -f "$OUT_FILE"
echo ""
echo "tcp vs v3 vs v4 receiver comparison complete ($TOTAL/$TOTAL runs)."
