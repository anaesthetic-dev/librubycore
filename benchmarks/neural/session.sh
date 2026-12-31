#!/usr/bin/env bash
# Run from a dedicated source snapshot. All persisted data lives outside Git.
set -euo pipefail
cd "$(dirname "$0")/../.."
state=$(realpath -m "${1:?supply an absolute state directory}")
limit=${2:-180000}
[[ $limit =~ ^[0-9]+$ && $limit -ge 1000 && $((limit%1000)) = 0 ]] || exit 2
if [[ ${RB_LAB_ADAPT:-0} == 1 && ${RB_LAB_JOINT:-0} != 1 ]]; then
  echo "RB_LAB_ADAPT requires RB_LAB_JOINT=1" >&2
  exit 2
fi
teacher_from=${RB_LAB_TEACHER_FROM:-0}
if [[ $teacher_from != 0 ]]; then
  [[ ${RB_LAB_JOINT:-0} == 1 && $teacher_from =~ ^[1-9][0-9]*000$ ]] || exit 2
fi
mkdir -p "$state"
if [[ ${RB_LAB_SESSION:-0} != 1 ]]; then
  export RB_LAB_SESSION=1 OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
  affinity=()
  if [[ ${RB_LAB_JOINT:-0} == 0 ]]; then
    cpu=$(python3 -B -c 'import os; print(min(os.sched_getaffinity(0)))')
    affinity=(taskset -c "$cpu")
  fi
  nohup setsid nice -n 10 "${affinity[@]}" timeout -k 20s 12570s \
    bash benchmarks/neural/session.sh "$state" "$limit" >>"$state/session.log" 2>&1 </dev/null &
  echo "Monitor with tail -f $state/session.log"
  exit
fi
exec 9>"$state/session.lock"
flock -n 9 || { echo "Another session owns $state"; exit 1; }
collector=lab
if [[ ${RB_LAB_JOINT:-0} == 1 ]]; then
  collector=campaign
  if [[ -n ${RB_LAB_REFERENCE:-} ]]; then
    exec 8<"$RB_LAB_REFERENCE/session.lock"
    flock -n 8 || { echo "Reference still running"; exit 1; }
  fi
fi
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
run_stage() {
  if (( teacher_from )); then
    "$@" | python3 -Bu benchmarks/neural/status.py "$state" --stream
  else
    "$@"
  fi
}
for ((n=1000;n<=limit;n+=1000)); do
  printf -v dir 'gen-%06d' "$n"
  [[ ! -e "$state/replay/STOP" ]] || break
  (( SECONDS < 12200 )) || break
  if [[ ! -s "$state/$dir/report.json" ]]; then
    run_stage python3 -B "benchmarks/neural/$collector.py" --state "$state/replay" --build "$build" \
      --goal "$n" --seconds "$((12300-SECONDS))"
    (( SECONDS < 12300 )) || break
    python3 -B -c 'import json,sys,pathlib
last = max(pathlib.Path(sys.argv[1]).glob("batch-*.json"),default=None)
sys.exit(0 if last and json.loads(last.read_text())[-1]["index"]+1 == int(sys.argv[2]) else 1)' "$state/replay" "$n" || break
    run_stage "$train_py" -B benchmarks/neural/train.py "$state" "$n"
  fi
  if (( teacher_from && n >= teacher_from )) && [[ ! -s "$state/large/$dir/report.json" ]]; then
    [[ ! -e "$state/replay/STOP" ]] || break
    (( SECONDS < 12300 )) || break
    run_stage "$train_py" -B benchmarks/neural/large.py "$state" "$n"
  fi
done
echo "Stopped cleanly $(date -u)"
