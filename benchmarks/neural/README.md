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
To pause cleanly, create an empty `replay/STOP` file in the state directory.
The collector finishes its current batch before the launcher releases the
temporary build. Remove the file before resuming. Avoid killing the shell
alone because its cleanup trap removes binaries that the child still needs.
Incomplete batches are replayed at restart.

The collector commits one JSON batch every 20 programs or 180 seconds.
A rejected execution stops collection with a reproducer in `failure.json`.
Each generation writes PyTorch state every five epochs, including the optimizer
and RNG, then exports a C header, 1,026 verification vectors and a report.
The last completed report determines the restart point.

## Single-site feedback experiment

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

The single-site run was paused at 75,480 programs. In a retrospective
check of the 74,000 report (587 validation programs), selecting an action
on the first two rounds with a 3% margin appeared to save 3.57% of CPU.
Applying those same choices to the last two rounds cost 0.51% extra.
The admission experiment separates discovery and confirmation.

## Joint admission on a four-CPU studio

Use a fresh checkout and state directory. Keep the original single-worker
campaign on its original source snapshot. If the reference has a session
lock file, the optional guard below prevents overlapping runs.

```sh
export RB_LAB_REFERENCE="$HOME/training/run01"
RB_LAB_JOINT=1 bash benchmarks/neural/session.sh "$HOME/training/run02" 180000
tail -f "$HOME/training/run02/session.log"
```

The admission controller runs before the first safepoint compiler analysis
for a method body or a loop. Its three choices are the existing behavior
(`base`), deferring the first attempt by 512 visits (`delay`) or by 4,096
visits (`defer`). A site may be deferred once before retirement. Explicit
callee promotion, recompilation and the existing safety checks remain
under VM control. This decision concerns safepoint compilation only.

The twelve inputs summarize the bytecode, live site hits, code-cache
occupancy, and a logarithmic estimate of the current Fixnum comparison
distance in a loop or its immediate caller. The distance is a hint and
does not establish a trip count. The model receives neither the workload
family nor its future invocation count. For a trained admission header,
use `RB_JIT=direct RB_NEURAL=admit-model`. Feedback headers use `model`.
Checkpoints and headers belong to one experiment only.

### Measurement and validation

* Each family rotates through short (81–124 iterations), medium (125–899),
  long (900–2,199) and reused (81–2,199 repeated eight times in one VM)
  workloads. Timings include JIT compilation during execution. The process
  startup and initial Ruby source compilation are excluded.
* Up to four pinned workers screen all three choices at one site or all
  nine combinations at two sites. Each intervention must match the
  interpreter checksum and VM steps and reach every requested site.
  Graphs outside this range are ineligible. A replay can use
  `RB_NEURAL=admit-delay`, `RB_NEURAL_TARGET=key` and optionally
  `RB_NEURAL_PARTNER=other_key:defer`. Parallel timings supply no labels.
* Workers exit before qualification on one CPU. Every plan gets eight
  serial measurements, with randomized order reversed in adjacent rounds.
  The first four select a proposal. The last four evaluate that exact
  proposal. Both halves must show over 3% median improvement and at least
  three wins against the baseline. Otherwise the label defaults to base.
  The critic receives marginal costs with the other site held at its
  confirmed decision. Both nodes of a pair are training targets.
* Reports score a complete plan per validation program. `cpu_ratio` uses
  the confirmation half. `discovery_ratio` covers the first half.
  `retested` evaluates the fastest proposal from discovery on the other
  half. `span_rule` defers for 4,096 visits when the encoded distance is
  positive and at most 80. The INT8 candidate must beat base, both fixed
  delays, that rule and any previous champion by 0.5% in both halves.
  Lifetime breakdowns reveal regressions on reused code. Only the training
  split supplies gradients. Test families remain outside selection.
* These are static replay estimates using first-visit features. A policy
  can change the features of later sites. Verify the exported model in a
  fresh build including inference overhead before claiming a JIT speedup.
  Rotating validation windows share programs and are correlated.

## Offline teacher comparison and distillation

On the training host, enable the teacher experiment for the joint collector
with a cumulative starting generation in multiples of 1,000. Keep the same
settings on restart. The ASCII monitor refreshes every five seconds. Ctrl-C
stops only the monitor. Its headings distinguish replay estimates
from live JIT measurements, with positive numbers for CPU savings.

```sh
state="$HOME/training/run02"
RB_LAB_JOINT=1 RB_LAB_TEACHER_FROM=3000 bash benchmarks/neural/session.sh "$state" 180000
python3 -B benchmarks/neural/status.py "$state" --watch
```

Training runs between collection intervals on CPU. The original models
keep their checkpoints and reports. Each large experiment lives in
`large/gen-NNNNNN/` with a checkpoint every five epochs including RNG
and optimizer state. An interrupted generation resumes from that checkpoint.
A completed one seeds the next. The manifest binds the code and settings to
the replay. Use a new experiment directory when changing them.

The comparison uses the same training programs, validation programs and
joint action grids across models. The dense network sees both sites and
their presence flags. The graph network also receives directed call edges.
The diffusion variant uses the graph backbone and two masking steps. At
evaluation it starts with both actions masked and integrates the possible
first reveals. These models have 502,341, 501,609 and 502,489 parameters
respectively. Each gets 15 epochs of minibatches of up to 256 programs.
Equal update counts do not imply equal inference cost.

Training targets use the two timing halves, penalizing disagreement between
them. Each of the four small networks starts from the same initialization.
The direct control learns action marginals from the measured joint costs.
Each distilled student gets 80% teacher probabilities and 20% measured
targets. All students get 60 full-batch epochs and use the same 316-byte
integer format. Their single-site inputs discard some context that was
available to the joint teachers. No teacher runs in the VM.

### Verify a frozen generation

Pause the collector before timing. Use the same compiler, flags and checkout
as the replay. Run this on the Linux training host with absolute paths.

```sh
gen=3000
folder=$(printf '%s/large/gen-%06d' "$state" "$gen")
builds=$(mktemp -d)
for model in direct dense graph diffusion; do
  nice -n 10 cmake -S . -B "$builds/$model" -DCMAKE_BUILD_TYPE=Release \
    -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON -DRB_ENABLE_LTO=OFF \
    -DRB_BUILD_TOOLS=ON -DRB_NEURAL_WEIGHTS="$folder/$model/policy.h"
  nice -n 10 cmake --build "$builds/$model" --target ruby-steady -j2
done
nice -n 10 python3 -B benchmarks/neural/check_large.py "$state" "$gen" "$builds"
```

The checker verifies 1,026 vectors per model. It runs four paired rounds
per validation program in fresh processes, reversing order on alternating
rounds. Each student competes against the default policy in its own binary.
The checker validates checksums, VM steps and policy activation and saves
the raw CPU samples in `live.json`. The monitor labels the last live result
with its own generation even as newer replay reports arrive. Validation
results do not establish generalization to the held-out test families.

## Reuse-aware admission and code generation

Start a separate replay to compare three execution strategies. Keep
`RB_LAB_ADAPT=1` set for collection, training and `check_large.py`.
This mode needs its own binaries, headers and checkpoint directory.
The default runtime and the original admission experiment remain available.

```sh
export RB_LAB_JOINT=1 RB_LAB_ADAPT=1 RB_LAB_TEACHER_FROM=1000
export RB_LAB_REFERENCE="$HOME/training/run02"
state="$HOME/training/run03"
bash benchmarks/neural/session.sh "$state" 180000
python3 -B benchmarks/neural/status.py "$state" --watch
```

| Action | Effect on the first safepoint compilation attempt |
|---|---|
| `base` | Follow the ordinary JIT policy. |
| `lean` | Retain structural and safety checks and emit guarded operations without forward fact propagation or local array scalar replacement. |
| `watch` | Defer for up to 4,096 visits. A subsequent loop entry or a changed caller invocation cancels the wait. |

The runtime checks reuse only during a policy-imposed wait. The next taken
backedge allows a watched loop to compile. An unpublished method site
uses the low 32 bits of the caller invocation in the otherwise unused
`last_use` field. A collision may prolong the wait up to the original
deadline. The JIT never uses the hint to prove any Ruby semantics.
Retirement resets the history. Rebuilds, guard retries and forced callee
promotion retain their own rules. `nn_wakes` counts cancelled waits and
`nn_lean_emits` counts actual lightweight publications.

Use `RB_NEURAL=adapt-model` with an adaptive header, or force an arm with
`adapt-watch` or `adapt-lean` in the experimental build. The adaptive
replay measures the previous fixed deadline as a paired control on the
same short-span sites. The monitor labels those two rules *Espera fija*
and *Detectar reuso*. On other sites both rules select the default so the
same baseline measurement supplies both scores. *Solo ligero* forces the
lightweight compiler wherever eligible. Test these controls separately
from the trained students.

The large teachers also fit relative log CPU costs using a smooth L1
penalty. The target puts 75% weight on the worse timing half, clips
log ratios and charges 0.01 per non-default decision. At inference, the
difference between plan and baseline log probabilities, multiplied by
−0.075, estimates that adjusted cost. A forecast saving below 1.5%
leaves the teacher on the baseline. *Prevision global* is this model
estimate. The replay rows show measured confirmation costs for the
chosen plans. The student still consumes only the current site's twelve
features. It learns marginal decision probabilities, and its chosen wait
can react to reuse in the VM. The forecast gate applies to the teachers
only. Only the live rows include the cost of running student inference.

## V4 multi-site experiment

The 316-byte policy is a frozen V3 control. Each V4 student uses 48
features, two hidden layers, six INT8 output rows and INT32 biases. The
parameter count in bytes excludes inference code, scratch, the other
models linked into the comparison binary and the offline teacher.

| Policy | Topology | Parameter bytes |
|---|---|---:|
| V3 control | 12 → 16 → 3 | 316 |
| Small | 48 → 64 → 32 → 6 | 5,720 |
| Big | 48 → 128 → 64 → 6 | 15,512 |

Start a fresh state directory from a trusted adaptive V3 checkpoint.
Use a separate source snapshot on the training host. Set `TRAIN_PYTHON`
to a CPU-capable Python with PyTorch. Keep the V3 session stopped while
the V4 worker owns its lock.

```sh
export RB_LAB_REFERENCE="$HOME/training/run03"
state="$HOME/training/run04"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/large/gen-009000/graph/policy.h" "$state/legacy.h"
bash benchmarks/neural/wide_session.sh "$state" 180000
python3 -B benchmarks/neural/wide_status.py "$state" --watch
```

Run the same launcher with the same directory to resume after a studio
restart. A STOP file under `replay/` requests an orderly pause. The session
checks its input manifest and holds an exclusive lock, writes replay batches
of 20 programs and saves model, optimizer and RNG state every epoch. Completed
live reports are the cut boundaries. The first cut is 200, the second 500,
then one every 500 programs. The cumulative goal can span many sessions.
The worker uses a single logical CPU for serial timing and one Torch thread.
It limits builds to two parallel jobs.

### Decisions and evidence

A program generates a pipeline of three to nine Ruby methods with optional
nested calls, a reader, a driver loop and changing arithmetic. Input families
are assigned permanently to training, validation or locked test splits.
Graph size depends on which sites actually reach the compiler. Replay accepts
up to 32 distinct sites per program. The data include short, medium, long
and repeated invocations. These are synthetic programs. Comparing V3 and V4
requires running both policies on the same cases.

| Digit | Decision at the first eligible safepoint compilation |
|---|---|
| 0 | Use the normal compiler. |
| 1 | Skip fact propagation and scalar replacement. |
| 2 | Watch for reuse, delaying at most 4,096 visits. |
| 3 | Propagate facts and skip local array scalar replacement. |
| 4 | Skip reader inlining and use the existing call analysis. |
| 5 | Watch for reuse, delaying at most 128 visits. |

The eligibility mask for 3 and 4 uses bytecode evidence. A selected action
may have no effect if the corresponding transformation was already ineligible.
All actions keep ordinary guards, exit, GC and retry handling. A model
never supplies machine instructions or asserts a type. The deployment choice
remains explicit via `RB_NEURAL=wide-small` or `wide-big` in a build with a
generated `wide.h`. `wide-rule` uses the distance heuristic, `adapt-model`
uses the frozen V3 header, and `wide-trace` records the graph. For replay,
`wide-023` applies three decisions in trace order, defaulting to 0 beyond
the plan. Discard any measurement whose observed key sequence fingerprint
or number of decisions differs from the trace. Trace keys never enter model
features.

The initial 12 features are extended with finer distance information, code
and frame properties, invocation, cache and GC history, changes in VM steps,
helper calls and exits since the preceding decision, and opcode counts.
Runtime history is per VM. Repeated invocations, sample families, program
indices and final timings are never supplied as labels at inference.

### Training and live validation

Each program measures a bounded set of plans including uniform choices,
the manual policy, mutations, and proposals from the preceding students.
There are four paired rounds in alternating order. The teacher fits a
risk-adjusted log CPU ratio over the measured plans only. A two-hop GNN
with 475,910 parameters estimates additive site contributions in context.
The students learn from both its masked distribution and measured plan
costs. They observe local features only. Training retains the first 200
programs and the latest 2,400, with test and validation families excluded.

Quantization-aware training uses the same Q6 activations, Q8 weights, Q14
biases and clipped half-up activation rounding as the C runtime. Each cut
checks the exported integer decisions against training on validation inputs
and checks 1,026 vectors per student against the C implementation. The
dashboard also compares decisions with unrounded weights of the same
trained networks. That comparison cannot measure the gain from QAT alone.

The live comparison recompiles the policy header and times all modes in the
same binary. Each of four rounds starts each policy in a fresh process.
The result is the geometric mean across programs of median paired CPU ratios.
The fixed panel uses eligible validation cases in the first 200 programs.
Up to 40 most recent validation cases outside that panel appear separately.
Positive values denote CPU savings relative to the ordinary JIT, including
feature extraction, inference and JIT compilation. The action counts use
the first round. An isolated nanosecond timer measures the network alone.
Recorded plans use the initial trace features, so the live run also tests
whether changing earlier decisions altered the history observed later.
Results are saved under `gen-NNNNNN/live.json`. No measured policy replaces
the default automatically.

The neural build selects AVX-512 VNNI for hidden-layer dot products on
supported hosts. Both scalar and auto-selected paths must match all 1,026
integer vectors. The dashboard times both paths separately.

### Diagnosing missed opportunities

At equal integer scores every predictor selects the lowest eligible action
index, including when the legal action list is in exploration order. The
14,000 checkpoint exposed a tie at score 151 between facts and soon. The
Python replay now matches the C scan and PyTorch argmax. This correction
preserves checkpoint tensors and keeps the validation assertion enabled.

```sh
python3 -B benchmarks/neural/wide_oracle.py "$state" 14000
# Use a neural build compiled with gen-014000/wide.h.
nice -n 10 python3 -B benchmarks/neural/wide_ablate.py build/neural "$state" 14000 "$state/ablation-14000.json"
```

The oracle reads all eligible validation programs through the specified cut
and compares the measured plans to the manual rule. Each of two reversed
pairs selects a winner for evaluation on the other pair. The cross estimate
averages these held-out log costs. The optimistic estimate selects and scores
on all four observations, favoring noise. Neither estimate includes inference
or searches unmeasured plans. The oracle never reads test costs into its scores.

Run the live ablation separately from training, with no concurrent timing.
It uses eight paired rounds per program. The diagnostic policy
`wide-big-nowatch` replaces every 4,096-visit wait with ordinary compilation.
`wide-big-bound` does so only for encoded distances above 80. Both preserve
the 128-visit action. Results show percent CPU savings overall, for long
programs and for short programs, in that order. The ordinary model and the
default runtime remain unchanged. The fixed and recent panels are validation
samples and cannot establish out-of-sample production performance.
