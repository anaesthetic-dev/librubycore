#!/usr/bin/env bash
# Autonomous resumable V10 training & evaluation loop (Compiled GBDT + QAT INT8 MLP).
set -euo pipefail

if [ "$#" -lt 2 ]; then
  echo "usage: bash benchmarks/neural/v10_session.sh <state-dir> <target-programs>" >&2
  exit 2
fi

STATE="$1"
TARGET="$2"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PY="${TRAIN_PYTHON:-python3}"
LEGACY="${STATE}/legacy.h"
BUILD_TMP="$(mktemp -d /tmp/v10-session.XXXXXX)"
trap 'rm -rf -- "$BUILD_TMP"' EXIT
BUILD_COLLECT="${BUILD_TMP}/collect"
BUILD_LIVE="${BUILD_TMP}/live"

if [ ! -f "$LEGACY" ]; then
  echo "missing ${LEGACY} (copy V9 group.h to ${LEGACY})" >&2
  exit 1
fi

mkdir -p "$STATE/replay"
exec 9>"$STATE/session.lock"
flock -n 9 || { echo "another V10 session holds $STATE/session.lock" >&2; exit 1; }

# Build collector binary once with V9 legacy weights (V10 modes work without V10 weights)
if [ ! -x "$BUILD_COLLECT/ruby-steady" ]; then
  cmake -S "$ROOT" -B "$BUILD_COLLECT" -DCMAKE_BUILD_TYPE=Release \
    -DRB_ENABLE_LTO=OFF -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON \
    -DRB_NEURAL_WEIGHTS="$LEGACY" -DRB_BUILD_TOOLS=ON -DRB_BUILD_TESTS=OFF >/dev/null
  cmake --build "$BUILD_COLLECT" --target ruby-core ruby-steady -j4 >/dev/null
fi

CUTS=(200 400 800 1200 1800 2400 3200 4000 5000 6000 8000 10000 15000 20000)
PREV=""

for GOAL in "${CUTS[@]}"; do
  if [ "$GOAL" -gt "$TARGET" ]; then break; fi
  if [ -f "$STATE/replay/STOP" ]; then echo "STOP marker present"; exit 0; fi
  CUT_DIR="$STATE/$(printf 'gen-%06d' "$GOAL")"
  if [ -f "$CUT_DIR/live.json" ]; then
    PREV="$CUT_DIR/v10_models.json"
    continue
  fi

  echo "=== V10 Cut $GOAL ==="
  t0=$(date +%s)
  if [ -n "$PREV" ] && [ -f "$PREV" ]; then
    "$PY" -B "$ROOT/benchmarks/neural/v10.py" "$BUILD_COLLECT" "$STATE" "$GOAL" --previous "$PREV"
  else
    "$PY" -B "$ROOT/benchmarks/neural/v10.py" "$BUILD_COLLECT" "$STATE" "$GOAL"
  fi
  if [ -f "$STATE/replay/STOP" ]; then echo "STOP marker present"; exit 0; fi
  t1=$(date +%s)

  "$PY" -B "$ROOT/benchmarks/neural/v10_train.py" "$STATE" "$GOAL" --legacy "$LEGACY"
  t2=$(date +%s)

  cmake -S "$ROOT" -B "$BUILD_LIVE" -DCMAKE_BUILD_TYPE=Release \
    -DRB_ENABLE_LTO=OFF -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON \
    -DRB_NEURAL_WEIGHTS="$CUT_DIR/v10.h" -DRB_BUILD_TOOLS=ON -DRB_BUILD_TESTS=OFF >/dev/null
  cmake --build "$BUILD_LIVE" --target ruby-core ruby-steady -j4 >/dev/null
  t3=$(date +%s)

  "$PY" -B "$ROOT/benchmarks/neural/v10_live.py" "$BUILD_LIVE" "$STATE" "$GOAL" --rounds 8
  t4=$(date +%s)

  echo "$((t1-t0)) $((t2-t1)) $((t3-t2)) $((t4-t3))" > "$CUT_DIR/stages.txt"
  "$PY" -B "$ROOT/benchmarks/neural/v10_status.py" "$STATE" --cut "$GOAL"
  PREV="$CUT_DIR/v10_models.json"
done

echo "V10 session complete up to $TARGET!"
