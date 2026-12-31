#!/usr/bin/env bash
# Run from a dedicated source snapshot. All persisted data lives outside Git.
set -euo pipefail
cd "$(dirname "$0")/../.."
state=$(realpath -m "${1:?supply an absolute state directory}")
limit=${2:-180000}
[[ $limit =~ ^[0-9]+$ && $limit -ge 1000 && $((limit%1000)) = 0 ]] || exit 2
mkdir -p "$state"
if [[ ${RB_LAB_SESSION:-0} != 1 ]]; then
  export RB_LAB_SESSION=1 OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
  cpu=$(python3 -B -c 'import os; print(min(os.sched_getaffinity(0)))')
  nohup setsid nice -n 10 taskset -c "$cpu" timeout -k 20s 12570s \
    bash benchmarks/neural/session.sh "$state" "$limit" >>"$state/session.log" 2>&1 </dev/null &
  echo "Monitor with tail -f $state/session.log"
  exit
fi
exec 9>"$state/session.lock"
flock -n 9 || { echo "Another session owns $state"; exit 1; }
echo "$$" > "$state/session.pid"
echo "Starting $(date -u) pid=$$"
train_py=${TRAIN_PYTHON:-/home/zeus/miniconda3/envs/cloudspace/bin/python}
[[ -x "$train_py" ]] || train_py=$(command -v python3)
"$train_py" -B -c 'import torch; print("torch",torch.__version__)'
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT
if [[ ! -e "$state/bin/ready" ]]; then
  cmake -S . -B "$build" -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON -DRB_BUILD_TOOLS=ON \
    -DRB_ENABLE_LTO=OFF -DCMAKE_BUILD_TYPE=Release
  cmake --build "$build" --target ruby-core ruby-steady -j1
  mkdir -p "$state/bin"
  cp "$build/ruby-core" "$build/ruby-steady" "$state/bin/"
  touch "$state/bin/ready"
else
  cp "$state/bin/ruby-core" "$state/bin/ruby-steady" "$build/"
  chmod +x "$build/ruby-core" "$build/ruby-steady"
fi
for ((n=1000;n<=limit;n+=1000)); do
  printf -v dir '%s/gen-%06d' "$state" "$n"
  [[ -s "$dir/report.json" ]] && continue
  (( SECONDS < 12200 )) || break
  python3 -B benchmarks/neural/lab.py --state "$state/replay" --build "$build" \
    --goal "$n" --seconds "$((12300-SECONDS))"
  (( SECONDS < 12300 )) || break
  "$train_py" -B benchmarks/neural/train.py "$state" "$n"
done
echo "Stopped cleanly $(date -u)"
