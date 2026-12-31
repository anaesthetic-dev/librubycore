# Neural JIT laboratory

This branch tests whether a learned policy can beat the existing safepoint
feedback on previously unseen Ruby programs after paying for inference.
It draws on [LLVM MLGO](https://llvm.org/docs/MLGO.html) for learned
compiler decisions and [Ansor](https://www.usenix.org/conference/osdi20/presentation/zheng)
for empirical search. This is an experiment in applying these ideas to a
compact Ruby runtime. The default build and public API stay unchanged.

## Detached training

Use a dedicated checkout on the training host with GCC, CMake, GNU Make,
Linux x86-64, Python 3.10+ and CPU PyTorch. Run the following command on
that host. The second argument is the cumulative goal, in multiples of 1,000.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
bash benchmarks/neural/session.sh "$HOME/training/run01" 180000
tail "$HOME/training/run01/session.log"
```

The launcher pins all work to one logical CPU and limits the session to
under 3.5 hours. It uses a session lock and a separate replay lock. Closing
SSH leaves the worker running. After a studio restart, run the same command
from the same checkout with the same state directory. This does not start
a stopped studio or schedule cloud resources. Check that the state volume
survives an actual restart before relying on it for long campaigns.

The source snapshot and persistent binaries must match the replay manifest.
Use a new state directory after compiler or generator changes. The launcher
caches the two measurement executables in `bin/`. Keep this directory private
and use only trusted sources, binaries, checkpoints and headers.
To stop at a collection boundary, send TERM to the Python collection
worker. To stop the whole session, terminate the timeout process group
after checking its PID. Incomplete batches are replayed at restart.

The collector commits one JSON batch every 20 programs or 180 seconds.
A rejected execution stops collection with a reproducer in `failure.json`.
Each generation writes PyTorch state every five epochs, including the optimizer
and RNG, then exports a C header, 1,026 verification vectors and a report.
The last completed report determines the restart point.

## What is measured

* The templates use 20 families, including calls, fields, mixed types,
  allocations and phase changes. Validation and test families are held
  apart from training. The test split is collected but excluded from fitting
  and selection. The first 1,000 cases are balanced. Later batches bias
  half the draws toward training families with larger measured gains.
* The ordinary interpreter supplies a checksum and VM step count. An
  untimed native trace identifies eligible sites and cached Ruby call
  edges. Each program samples one site for a paired comparison of the
  existing heuristic, keeping native execution, and pausing for 512 hits.
  The order is randomized and reversed across four rounds. Each measurement
  starts a fresh process and includes native compilation inside the timed
  workload. A winner must reduce median paired CPU time by at least 3%
  and win at least three quarters of the pairs. Unstable and ineligible
  sites are recorded separately.
* A sparse GNN, a conditional denoiser with eight refinement steps and
  a small student learn from the original anchor set and the most recent
  4,000 programs. Graph teachers learn measured action costs. A challenger
  must beat both the previous champion and the current heuristic by 0.5%
  on replay to become the offline champion. Generation zero means the
  heuristic remains ahead. A random arm and the best observed arm provide
  context. Choosing the fastest measured arm after the fact favors noise.
* Replay scores estimate one intervention per program. They cannot establish
  end-to-end speedups when a model acts on every site. Check the exported
  policy in a fresh build before promotion. No live production model is
  replaced automatically.

## Runtime and verification

```sh
gen="$HOME/training/run01/gen-001000"
cmake -S . -B build/neural -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON \
  -DRB_NEURAL_WEIGHTS="$gen/policy.h" -DRB_BUILD_TOOLS=ON -DRB_ENABLE_LTO=OFF
cmake --build build/neural --target ruby-core ruby-steady -j1
python3 -B benchmarks/neural/verify.py build/neural "$gen/vectors.json"
RB_JIT=direct RB_NEURAL=model build/neural/ruby-core -e 'i=0; while i<5000; i+=1; end; i'
```

The student uses 12 inputs, 16 hidden units and three scores with
240 signed INT8 weights and 19 INT32 biases (316 B of parameters).
The C implementation uses integer dot products and a clipped hidden layer.
The isolated forward-pass timer excludes feature collection. The graph
teachers and optimizer remain on the training host.

Without weights, `model` falls back to the ordinary heuristic.
`RB_NEURAL=trace` records the first eligible sample and observed call
edges. `keep` and `pause` force experimental actions. `RB_NEURAL_TARGET`
restricts them to a replay key within a fixed build and program.
The model recomputes after 64 eligible samples, a change in completion
category or a pause. Guard failures, VM polls, GC, OOM, invalidation and
code publication stay under the existing VM rules. The optional build
retains the 64 KiB cache metadata cap. CI uses synthetic weights for ABI
and differential checks. The regular Optcarrot job measures the default
build.

## First campaign

A 1,000-program pilot on one Linux CPU left the default heuristic ahead.
In the expanded 20-family pilot the training split had 600 programs and
450 observed graph edges. On 200 validation programs the quantized
student scored 1.0104 times the baseline CPU time in replay. The best
observed actions scored 0.9845. The C student matched all 1,026 Python
vectors. These are initial diagnostics. The 5% speed target, 1% runtime
adaptation budget, whole-program holdouts and stability across studio
restarts still require independent qualification.

The current controller selects safepoint retry behavior. Further research
includes joint call-site decisions, explicit online exploration budgets,
admission, eviction and inlining policies, and verified IR search.

## Coupled decisions on a four-CPU studio

Use a fresh checkout and state directory for this experiment. Keep the
original single-worker campaign on its original source snapshot. When
the reference has a session lock file, set the optional guard below.

```sh
export RB_LAB_REFERENCE="$HOME/training/run01"
RB_LAB_JOINT=1 bash benchmarks/neural/session.sh "$HOME/training/run02" 180000
tail -f "$HOME/training/run02/session.log"
```

The guard refuses to start while the reference holds its lock. The new
collector pins up to four discovery processes to separate logical CPUs.
It screens all three choices per site, including all nine combinations
for two sites. Each candidate must match the interpreter checksum and VM
steps and reach every requested site. Graphs outside the one-to-two-site
range are ineligible. The optional neural build accepts a second
`RB_NEURAL_PARTNER=key:action` with a distinct primary target.

All workers exit before qualification on one CPU. Training programs
with two sites replay six combinations in four paired rounds, reversing
order every other round. One site varies across all three choices with
the other held at baseline or at the screening proposal. Only serial
measurements supply labels. A conditional example requires the pair to
beat baseline and both isolated changes by over 3% with at least three
wins in four rounds against each. The validation and test splits retain
the full factorial replay. Neither supplies training examples.

`int8` still scores a single intervention. The promotion gate uses
`joint_int8` on validation, selecting a recorded plan from the first
feature vector at each site. This estimates static decisions. Measuring
the deployed adaptive model and its inference overhead remains a
separate step. To measure discovery scaling, run `campaign.py` with
`--workers 1` and `--workers 4` in separate fresh directories using the
same binaries, seed and first 1,000 programs. Compare the sum of
`screen` seconds separately from end-to-end checkpoint time.
