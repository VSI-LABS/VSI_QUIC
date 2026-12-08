#!/usr/bin/env bash
set -u

# ============================
# Editable Session Receiver Config
# ============================
PORT="${PORT:-8086}"
OUT_DIR="${OUT_DIR:-/home/vithurshan/Documents/quic/session_exp_out}"
CONFIG_FILE="${CONFIG_FILE:-cc_config.json}"
PROFILE="${PROFILE:-wifi}"
# ============================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RECV_BIN="${SCRIPT_DIR}/build/udp_receiver_v3"
CFG_PATH="${SCRIPT_DIR}/${CONFIG_FILE}"

if [[ ! -x "$RECV_BIN" ]]; then
    echo "Error: $RECV_BIN not found. Build first: cmake -S . -B build && cmake --build build"
    exit 1
fi
if [[ ! -f "$CFG_PATH" ]]; then
    echo "Error: Config file not found: $CFG_PATH"
    exit 1
fi

rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

cleanup() {
    local count=0
    if [[ -d "$OUT_DIR" ]]; then
        count="$(find "$OUT_DIR" -maxdepth 1 -type f | wc -l)"
    fi
    echo ""
    echo "Session receiver stopped. Files received in $OUT_DIR: $count"
}
trap cleanup EXIT

echo "Starting multi-session receiver (dir=$OUT_DIR, port=$PORT, profile=$PROFILE)"
echo "Press Ctrl+C after exp_session_sender.sh finishes."
"$RECV_BIN" --dir "$OUT_DIR" "$PORT" --config "$CFG_PATH" --profile "$PROFILE" &
CHILD_PID=$!
trap 'kill -TERM "$CHILD_PID" 2>/dev/null; wait "$CHILD_PID" 2>/dev/null' INT TERM
wait "$CHILD_PID"
