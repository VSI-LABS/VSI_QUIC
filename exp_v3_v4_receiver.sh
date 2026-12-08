#!/usr/bin/env bash
set -u

# ============================
# Editable v3 vs v4 Receiver Config (Ethernet default)
# ============================
PORT="${PORT:-8086}"
OUT_FILE="${OUT_FILE:-/home/vithurshan/Documents/quic/exp_out.iso}"
CONFIG_FILE="${CONFIG_FILE:-cc_config.json}"
PROFILE="${PROFILE:-ethernet}"
ROUNDS="${ROUNDS:-3}"
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
V3_RECV="${SCRIPT_DIR}/build/udp_receiver_v3"
V4_RECV="${SCRIPT_DIR}/build/udp_receiver_v4"
CFG_PATH="${SCRIPT_DIR}/${CONFIG_FILE}"

if [[ ! -x "$V3_RECV" ]] || [[ ! -x "$V4_RECV" ]]; then
    echo "Error: binaries not found in ${SCRIPT_DIR}/build. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$CFG_PATH" ]]; then
    echo "Error: Config file not found: $CFG_PATH"
    exit 1
fi

TOTAL=$(( ROUNDS * 2 ))
RUN=0

echo "Starting 1-to-1 v3 vs v4 receiver ($ROUNDS rounds = $TOTAL runs, port=$PORT, profile=$PROFILE)"

for r in $(seq 1 "$ROUNDS"); do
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
echo "v3 vs v4 receiver comparison complete ($TOTAL/$TOTAL runs)."
