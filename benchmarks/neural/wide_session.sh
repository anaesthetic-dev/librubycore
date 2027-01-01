#!/usr/bin/env bash
# CPU-only lab. Keep all checkpoints on the studio volume and builds in /tmp.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$(realpath -m "${1:?provide the state directory}")
goal=${2:-180000}
lab=${WIDE_EXPERIMENT:-wide}
view=$lab
case "$lab" in
    wide) model=models.json ;;
    plan) model=plan_models.json ;;
    split) model=split_models.json; view=plan ;;
    residual) model=residual_models.json ;;
    fused) model=fused_models.json ;;
    group) model=group_models.json ;;
    *) exit 2 ;;
esac
[[ $goal =~ ^[0-9]+$ && $goal -ge 200 ]] || exit 2
mkdir -p "$root/replay"
[[ -s "$root/legacy.h" ]] || { echo "Missing $root/legacy.h (use the frozen predecessor header)"; exit 2; }
if [[ ${WIDE_WORKER:-0} != 1 ]]; then
    export WIDE_WORKER=1 OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
    nohup setsid nice -n 10 timeout -k 30s 12570s bash benchmarks/neural/wide_session.sh \
        "$root" "$goal" >>"$root/session.log" 2>&1 </dev/null &
    echo "Monitor with python3 -B benchmarks/neural/${view}_status.py '$root' --watch"
    exit
fi
exec 9>"$root/session.lock"
flock -n 9 || { echo "Session already active"; exit 1; }
if [[ -n ${RB_LAB_REFERENCE:-} ]]; then
    exec 8<"$RB_LAB_REFERENCE/session.lock"
    flock -n 8 || { echo "Reference is still measuring"; exit 1; }
fi
echo "Starting $(date -u) pid=$$"
py=${TRAIN_PYTHON:-/home/zeus/miniconda3/envs/cloudspace/bin/python}
[[ -x "$py" ]] || py=$(command -v python3)
"$py" -B -c 'import torch; print("torch",torch.__version__)'
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT
# A new studio may mount the persistent volume at a different path.
(sha256sum src/*.[ch] src/*.inc tools/steady.c benchmarks/neural/{cases,lab,wide,wide_train,wide_live,wide_export}.py
 if [[ $view = plan || $lab = residual || $lab = fused || $lab = group ]]; then
     sha256sum benchmarks/neural/plan{,_train,_live,_verify}.py
     grep -q '^#define RB_NN_WIDE 1' "$root/legacy.h" || { echo "Expected a frozen V4 header" >&2; exit 2; }
 fi
 if [[ $lab = split || $lab = residual || $lab = fused || $lab = group ]]; then
     sha256sum benchmarks/neural/split{,_train}.py
     grep -q '^#define RB_NN_V5 1' "$root/legacy.h" || { echo "Expected a frozen V5 header" >&2; exit 2; }
 fi
 if [[ $lab = residual || $lab = fused || $lab = group ]]; then
     sha256sum benchmarks/neural/residual{,_train,_live}.py
     grep -q '^#define RB_NN_V6 1' "$root/legacy.h" || { echo "Expected a frozen V6 header" >&2; exit 2; }
 fi
 if [[ $lab = fused || $lab = group ]]; then
     sha256sum benchmarks/neural/fused{,_train,_live}.py
     grep -q '^#define RB_NN_V7 1' "$root/legacy.h" || { echo "Expected a frozen V7 header" >&2; exit 2; }
 fi
 if [[ $lab = group ]]; then
     sha256sum benchmarks/neural/group{,_train,_live}.py benchmarks/real/*.rb benchmarks/lua_compare/records.rb
     grep -q '^#define RB_NN_V8 1' "$root/legacy.h" || { echo "Expected a frozen V8 header" >&2; exit 2; }
 fi
 sha256sum <"$root/legacy.h") >"$build/manifest"
if [[ -e "$root/manifest" ]]; then
    cmp "$build/manifest" "$root/manifest" || { echo 'Use a fresh directory for a changed experiment'; exit 1; }
else
    cp "$build/manifest" "$root/manifest"
fi
cp "$root/legacy.h" "$build/policy.h"
cmake -S . -B "$build" -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON -DRB_BUILD_TOOLS=ON \
    -DRB_ENABLE_LTO=OFF -DCMAKE_BUILD_TYPE=Release -DRB_NEURAL_WEIGHTS="$build/policy.h" >"$root/build.log"
cmake --build "$build" --target ruby-core ruby-steady -j2 >>"$root/build.log"
mkdir "$build/base"
cp "$build/ruby-core" "$build/ruby-steady" "$build/base/"
stopping() { [[ -e "$root/replay/STOP" || $SECONDS -ge 12200 ]]; }
# First get a rapid comparison on 200 programs. Then amortize compilation and
# live validation over larger cuts. Freeze search proposals before each cut.
previous=
for ((n=200;n<=goal;)); do
    printf -v gen '%s/gen-%06d' "$root" "$n"
    if [[ ! -s "$gen/live.json" ]]; then
        stopping && break
        begin=$SECONDS
        python3 -Bu "benchmarks/neural/$lab.py" "$build/base" "$root" "$n" \
            ${previous:+--previous "$previous/$model"}
        stopping && break
        collected=$SECONDS
        "$py" -Bu "benchmarks/neural/${lab}_train.py" "$root" "$n" \
            ${previous:+--previous "$previous/state.pt"}
        stopping && break
        trained=$SECONDS
        cp "$gen/$lab.h" "$build/policy.h"
        cmake --build "$build" --target ruby-steady -j2 >>"$root/build.log"
        rebuilt=$SECONDS
        python3 -Bu "benchmarks/neural/${view}_live.py" "$build" "$root" "$n"
        if [[ $lab = group ]]; then
            echo "$((collected-begin)) $((trained-collected)) $((rebuilt-trained)) $((SECONDS-rebuilt))" >"$gen/stages.txt"
        fi
        python3 -B "benchmarks/neural/${view}_status.py" "$root"
    fi
    previous=$gen
    if (( n==200 )); then n=500
    elif [[ $lab = group && $n -ge 5000 ]]; then n=$((n+1000))
    else n=$((n+500))
    fi
done
echo "Stopped cleanly $(date -u)"
