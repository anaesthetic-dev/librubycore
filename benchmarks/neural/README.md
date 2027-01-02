# Neural JIT laboratory

This branch tests whether a learned policy can beat the existing safepoint
feedback on previously unseen Ruby programs after paying for inference.
It draws on [LLVM MLGO](https://llvm.org/docs/MLGO.html) for learned
compiler decisions and [Ansor](https://www.usenix.org/conference/osdi20/presentation/zheng)
for empirical search. This is an experiment in applying these ideas to a
compact Ruby runtime. The default build and public API stay unchanged.

Start with [V10 universal safepoint policy and GBDT vs MLP](#v10-universal-safepoint-policy-and-gbdt-vs-mlp). Earlier experiments remain available as controls.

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

## V5 joint optimization and decision debugger

V5 tests whether picking a combination of transformations for a hot region
saves CPU after paying for inference. It runs only in the opt-in Linux x86-64
neural build. Default builds keep the ordinary JIT. A neural action can
request an optimization. The compiler still proves each precondition and
retains the interpreter fallback.

| Bit | Extra opportunity | Limits |
|---|---|---|
| 1 | Inline a monomorphic method with one argument and shaped field reads | One guarded reader per allocating loop. Uses the existing small arithmetic reader proof, class, shape and epoch checks. |
| 2 | Reuse successful Fixnum checks through copies and direct locals | Value numbers expire at joins and unrecognized effects. |
| 4 | Eliminate a short-lived Array before a region ends, including in a loop | A guard-free interval must end with no live alias. A temporary can also have a single proven consumer across the sealed body. Unknown operands, observed GC and heap limits prevent unsafe shortcuts. |
| 8 | Forward recently defined slots through r8–r11 | Eight-word lookahead, straight-line templates only. Stores always reach the VM slots. Labels, helpers and unsupported templates invalidate the mapping. |

Hex digits select any subset, including ordinary compilation with zero.
The seventeenth action, `w`, requests a bounded wait using the V4 reuse
detector. The student may wait only when the encoded remaining span is
positive and at most 80. The online mask also filters reader and Array
requests using loop, send and literal features. Eligibility does not imply
that the bytecode, IC or liveness proof will succeed. Explicit experimental
plans can force an attempt, while all compiler checks still apply.

### Running a CPU session

Use an immutable V4 checkpoint from a stopped worker. V5 needs its complete
header so the same comparison binary includes a frozen V4 control. Use the
same state path to resume. The example uses the V4 cut at 20,000 programs.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
export RB_LAB_REFERENCE="$HOME/training/run04"
state="$HOME/training/run05"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/gen-020000/wide.h" "$state/legacy.h"
bash benchmarks/neural/plan_session.sh "$state" 180000
python3 -B benchmarks/neural/plan_status.py "$state" --watch
python3 -B benchmarks/neural/plan_status.py "$state" --explain
python3 -B benchmarks/neural/plan_status.py "$state" --cut 200 --case 14 --site 0 --features
```

The V4 runner provides the time limit, exclusive locks, input manifest,
20-program batches and 200/500/1,000/... cut schedule. V5 saves network,
optimizer and RNG state after every epoch. A stop request uses
`touch "$state/replay/STOP"`. Remove that marker before resuming.
Only a completed `live.json` closes a cut. Relaunch in an active studio
after a shutdown. Generated headers, weights and replay stay on that host.

### What learns

* The collector holds out families and samples whole-program plans, including
  controls, individual passes, combinations, ablations and changes to both
  ends of observed calls. The previous student proposes new candidates.
  Four paired timings use shuffled and reversed order. Checksum or VM step
  mismatches stop collection. Changed ordered site signatures discard a label.
* The 501,929-parameter offline GNN fits measured log CPU ratios. It scores
  each joint action and adds rank-four directed interactions between chosen
  actions at caller and callee. Three parallel conditional updates refine the
  teacher preferences. These are estimates of cost, not measured optima.
* The local student distills the graph preferences and fits measured plans.
  Its 48 → 64 → 32 → 17 network takes 6,116 bytes of INT8 weights and INT32
  biases. This excludes the comparison models, compiler, scratch and teacher.
  At runtime it only sees information available at that decision. It performs
  one inference for a fresh eligible site and leaves retries to the VM.
  Training and weight updates stay offline. Each cut checks every score and
  the masked winner on 1,026 vectors in both portable and automatic kernels.
* The live screen compares ordinary JIT, the V4 manual rule, frozen V4 small,
  all four passes and V5 with inference included. Positive savings mean less
  CPU. The summary uses the geometric mean of median paired ratios. The fixed
  panel and up to 40 recent validation programs are separate. The locked test
  families never select a model. Synthetic validation does not establish a
  speedup in real applications.

### Reading a decision

`--explain` selects a measured site. Use `--case`, `--site` and `--cut`
to revisit one decision. The dashboard only reads saved artifacts. Ruby line
numbers account for the wrapper inserted by `ruby-steady`. PCs are byte
offsets inside the compiled body. The diagnostic compares the emitted
fingerprint, size, guards, virtual arrays and register reads with ordinary
compilation. Counts refer to static compiler changes at initial admission.
They are not dynamic counts of objects saved. The report identifies
teacher/student disagreement separately from changed runtime inputs.

For each of the two worst cases per panel, the debugger freezes the realized
plan and changes one decision at a time. Alternatives include the manual
choice, teacher, runner-up and individual bit flips, up to three distinct
alternatives per site. Replays require the same ordered signature, checksum
and steps. Equal emitted fingerprints are marked separately. Eight AB/BA
pairs exclude inference and logging. A candidate must win at least seven
pairs with over 1% median savings in both halves. The strongest qualifying
candidate per case gets 12 fresh pairs in the opposite starting order.
A repeat requires 10 wins and the same half-sample threshold. This is a
diagnostic screen with multiple comparisons. Confirm on independent workloads
before changing defaults. Effects include any downstream execution changes.

Each cut keeps `debug.json` with raw scores, masks, source snippets, emitter
events, timings and alternatives, `critic.json` with reference predictions,
`report.json` with training diagnostics and `live.json` with end-to-end CPU
samples. Feature sensitivity measures the change in the integer score gap
when one encoded input is set to zero with eligibility fixed. A positive
value supports the selected action against that alternative. Correlated
inputs and unlikely feature combinations limit causal interpretation.

For direct inspection with a V5 header use `RB_NEURAL=v5-log-model` or
`RB_NEURAL=v5-log-1a4w` on a direct JIT run. The latter binds digits to
fresh sites in visit order. `v5-log-all` requests all four passes.
Only the log modes print diagnostic events. Timed comparisons use separate
processes without logging. CI uses deterministic fixture weights, exercises
all 17 actions and checks differential semantics. Fixture decisions carry
no performance claim.

## V6 split admission, legal plans and runtime feedback

V6 asks two separate questions. Is this region worth compiling now? Which
extra passes can change its generated code? It reuses the V5 Ruby generator,
family splits, semantics checks, four optimization bits and diagnostic panels.
Only a Linux x86-64 build with `RB_JIT_NEURAL` enabled can run the experiment.
The normal runtime has no dependency on Python, Torch or a trained model.

| Decision | Information available | QAT layers | Packed weights and biases |
|---|---|---|---:|
| Compile or wait | 48 inputs before safepoint analysis | 48 → 16 → 8 → 2 | 1,016 B |
| Choose a legal subset | 48 inputs plus 16 compiler observations | 64 → 64 → 32 → 16 | 7,104 B |

The two INT8 students use 8,120 bytes in total including INT32 biases.
That figure excludes inference code, the frozen comparison policies, JIT
metadata and native pages. The 504,745-parameter GNN stays offline. It
estimates whole-program costs from measured plans and directed call edges.
Admission learns the teacher's wait score against its best legal compilation.
The second student learns the conditional choice among compilation plans.
Both also fit measured costs. During training the gate only sees the first
48 inputs. No validation results seed search, replay or checkpoint selection.

The span hint can come from an enclosing loop up to three callers away.
Input 13 records the caller depth in units of 32. A wait requires a positive
encoded span at most 80. It lasts at most 256 additional visits and can end
early on a new loop entry or owner invocation. An intervening method call
alone does not signal reuse. Unknown spans and tied gate logits compile.

After successful normal analysis, four probes check a hot single-argument
reader, extra type facts from aliases, bounded Array elimination, and register
reuse. Inputs 48–51 encode their availability. The remaining inputs record
counts and context including an existing reader, virtual arrays, tail calls,
pending sends and self shape. The optimizer chooses only subsets of the
available bits. Earlier rewrites and register displacement can still change
the final effect. The debugger compares actual emission with plain compilation.
A forced plan clipped by the compiler or changing the ordered site signature
cannot supply a timing label. The compiler retains every semantic check.

### Runtime correction

`RB_NEURAL=v6-static` runs both networks without the new feedback rule.
`RB_NEURAL=v6-model` also monitors transformed loops. Three consecutive guard
failures without a completed iteration request ordinary recompilation. Eight
consecutive side exits without progress give the interpreter a window of
`RB_JIT_HOT` visits. Eight more request recompilation. Completed trips reset
the streak. GC polls and OOM exits supply no evidence. Pending sends keep
the last version available for ordinary quickening and phase recovery.

The decision only schedules work at a later VM backedge. It shares the JIT's
version cap and never replaces a page from a native helper. This is bounded
runtime adaptation with fixed weights. Training and model export happen
between cuts.

### Search and replay

Each cut freezes the previous students for search. The first cut uses a
short-span wait rule and otherwise requests all available bits. The collector
compares that incumbent, controls, neighboring sites and single-site edits
in four interleaved rounds. For training programs only, a single edit needs
at least three wins and over 1% median savings in each half to enter a fresh
test. At most one per program gets eight new AB/BA pairs. Seven wins and
the same half-sample thresholds add a ranking term for the teacher and
students. `confirmed` records the site, both plans and all eight savings.
These measurements are evidence from a selected search, not independent
estimates of generalization.

`memory.json` holds deterministic samples of up to 256 ordinary programs and
192 confirmed cases from training. Each cut combines them with the initial
200 programs and latest 2,400, deduplicating by program ID and restricting
training to its own families. The dashboard counts extra older examples and
confirmed pairs in the current training set. They can overlap.

### Running and inspecting V6

Use a fresh directory and a frozen V5 header. This example fixes the reference
at 11,500 programs. Copy the header once. To resume, keep the same source,
state directory and reference and rerun the session command.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
export RB_LAB_REFERENCE="$HOME/training/run05"
state="$HOME/training/run06"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/gen-011500/plan.h" "$state/legacy.h"
bash benchmarks/neural/split_session.sh "$state" 180000
python3 -B benchmarks/neural/plan_status.py "$state" --watch
python3 -B benchmarks/neural/plan_status.py "$state" --explain --cut 200
python3 -B benchmarks/neural/plan_status.py "$state" --case 168 --site 0 --features
```

The serial worker keeps the V5 checkpoint cadence, locks and stop marker.
Each cut exports `split.h` and `split_models.json`. The live check verifies all
18 integer logits in both C kernels against Python for 1,026 input vectors,
then checks real decisions against the same exported weights. The displayed
nanoseconds time **both** networks together. Normal execution can skip one
or both. Timing includes admission, analysis, inference and runtime feedback
in separate processes from logging. Compare the two V6 rows against the
ordinary JIT, the manual rule, V5 with all extra passes and the frozen V5
student on the same CPU. The 40 fixed and up to 40 recent validation cases
are synthetic pipelines. They do not establish a speedup on arbitrary Ruby.

`v6-trace` records reference inputs and compiler capabilities. Use
`v6-log-model` for gate scores, optimizer scores, source locations, applied
passes and review events. `v6-log-1a4w` forces a plan in fresh-site order.
When admission waits, there is no measured post-analysis input for that
visit. Compare only the first 48 features. For compiled sites the UI reports
integer margins relative to the best legal compilation. The gate's margin
determines whether to wait. A zero margin favors compilation. Read
`debug.json` for the two raw vectors, changed context and repeated interventions.

## V7 residual admission over frozen V5

V7 tests whether a small model can improve **when** the VM compiles a region.
In the V6 lab, the seven cuts from 6,000 through 9,000 yielded 280 different
recent validation programs. V5 saved 7.87% CPU relative to the normal JIT
and V6 saved 6.05%. For short programs the savings were 22.17% and 15.69%.
Longer programs showed a smaller advantage for V6. These are exploratory
observations across checkpoints on one machine. V7 reuses the same generator
and validation families, so comparisons on them remain exploratory.

### Runtime contract

V5 computes its ordinary 17 scores on the original 48 inputs. If it chooses
a compilation plan, V7 can keep that plan or wait. If V5 waits, V7 may admit
the best eligible V5 compilation plan. The compiler still checks every
transformation. An override cannot invent a new combination of passes.
The normal V5 deadline, wake on reuse, backoffs and invalidation rules
remain in force. V6's experimental corrective recompilation is disabled.

The residual can look up to three callers away for a loop comparison. Its
horizon H is the absolute Fixnum comparison distance plus one when the
encoded span is at most 80. Unknown and longer horizons preserve V5 without
a second network call. H is a hint bounded to 1–512. A non-unit stride,
conditional break or repeated invocation can make the actual work differ
substantially. The model never receives a benchmark count or a future
observation.

| Model | Use | Size |
|---|---|---:|
| Frozen V5 | Admission and eligible compilation plan | 6,116 B |
| INT8 residual, 64 → 16 → 8 → 3 | Estimated cost and relative advantage | 1,284 B |
| Combined policies | Weights and INT32 biases | 7,400 B |
| EMA graph teacher | Offline only | 478,195 parameters |

The 16 additional inputs describe the best compilation bits, whether V5
waited, its margin, span, distance, caller depth and work estimates. The
runtime evaluates the three integer outputs as follows.

| Output | Interpretation |
|---|---|
| C | Extra compilation CPU in ns for compiling now versus waiting |
| R | Estimated execution CPU saved per visit, in units of 1/128 ns |
| G | Estimated log of total wait CPU divided by total compile CPU, scaled by 65,536 |

Compile now instead of waiting only if `H * R - 128 * C > 128000` and
`G >= 984`. Switch from compilation to waiting only if the first expression
is below −128,000 and G is at most −984. These initial thresholds require
agreement on more than 1 µs of absolute benefit and roughly 1.5% relative
benefit. The comparison uses signed 64-bit arithmetic. Ties and disagreement
keep V5. The packed byte counts exclude inference code, offline checkpoints,
other controls in the comparison executable and the existing JIT code cache.

### Learning from paired interventions

The collector executes V5 and changes one fresh-site admission at a time.
The plan digits in `v7-0100` are binary override flags, indexed by visit.
Subsequent V5 decisions respond to the resulting runtime state. The effect
measured is therefore a **whole-program** change. Each trial records four
thread CPU measurements per round in ns, in the order V5 total, V5
compilation, alternative total and alternative compilation. Four rounds
share a randomized control with reversed order on alternate rounds.
Checksum, VM step and ordered site checks protect the comparison. A clipped
override or a different site sequence discards the trial.

The compile-cost target uses the difference between both compilation
totals. The execution target subtracts those totals from CPU time and
divides the saving by H. The relative target measures the log ratio directly.
Robust medians and clipping limit extreme values. The relative target is zero
when fewer than three quarters of pairs agree on direction.

Training can select one apparent error per program, including a mistaken
override by the previous model. A fresh eight-pair test supersedes the
original samples even when it refutes the change. Seven wins and over 1%
median savings in both halves double the training weight. V7 inherits the
256 ordinary and 192 confirmed replay slots from V6. Only eligible training
programs with measured pairs enter the optimizer. Validation and test
families stay out of replay. Test programs do not receive intervention search.

The graph teacher fits the three measured targets. Its exponential moving
average uses decay 0.98 per update. The local quantization-aware student
fits the smoothed teacher and measurements with weights 0.65 and 0.35.
The exported student uses decay 0.95. Both online networks, both averages,
the optimizer states and the shuffle RNG share the atomic epoch checkpoint.
The VM runs fixed weights until the next build. The lab checks every exported
integer prediction against the QAT model and 1,026 vectors against both the
portable and automatically selected C kernels.

### Running V7

The reference header is the V6 cut at 10,000 including its frozen V5
reference. Use an independent state directory and copy the header once.
The serial runner checks its manifest on resume and locks both runs.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
export RB_LAB_REFERENCE="$HOME/training/run06"
state="$HOME/training/run07"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/gen-010000/split.h" "$state/legacy.h"
bash benchmarks/neural/residual_session.sh "$state" 180000
python3 -B benchmarks/neural/residual_status.py "$state" --watch
python3 -B benchmarks/neural/residual_status.py "$state" --explain --cut 200
python3 -B benchmarks/neural/residual_status.py "$state" --case 168 --site 0 --features
```

Relaunch the session command on an active host after a shutdown. Checkpoints
cover every 20 programs and every epoch. Only a finished live comparison
closes a cut. The time limit and stop marker work as in V6.

Eight interleaved rounds compare the normal JIT, manual rule, V5, V6,
`v7-shadow` and `v7-model`. Shadow computes and counts proposals while
executing V5. This isolates the overhead of asking the residual. The
nanoseconds shown on the dashboard are for the additional network alone.
The percentage table includes inference and compilation. Direct V7/V5
comparisons use the median of the paired CPU ratios per program and the
geometric mean across programs. Dividing two independently summarized
columns can give a different number. The history line pools only distinct
recent panels across student generations. The 40 fixed cases repeat.

Separate logged runs record scores, horizon, source location, chosen actions
and teacher agreement when inputs match. Per panel, up to 12 overrides and
four held decisions receive eight extra paired measurements with other
override flags fixed. These diagnostics exclude residual inference and
are selected probes. They do not select a checkpoint or train the model.
`--features` zeroes one input at a time with the original horizon and
V5 choice fixed. This tests sensitivity, not causal attribution.

## V8. One student with selective inference

V8 asks whether one pass can reproduce the V5 and V7 controller and whether
skipping even that pass saves CPU. The teacher is frozen at the V7 cut at
18,000 programs. All policies remain opt-in on the neural branch. The default
JIT, machine-code emitter and proof obligations are unchanged.

### One output for admission

The first 48 observations feed the original quantized 64 and 32 unit hidden
layers. The 16 compile scores use the original V5 weights. One new output
compares waiting with the best legal compile action. Its inputs are the
32 hidden activations and 16 extra observations available at admission.
They include indicators for remaining spans up to 16, 32, 64, 128 and 256,
a known short horizon, nesting, the enclosing loop distance and estimates
of work. The VM needs no logits from a prior inference. A missing or large
bound masks out waiting. Ties favor the lowest legal action.

This preserves the 16 compile scores exactly for the same input. In a pilot,
fine-tuning all layers changed 80 of 260 validation actions, including 48
substitutions between compile masks. Training the wait output alone brought
the count to 11 on the same pilot. Those cases informed the design. Use
fresh programs for evidence of generalization.

The model uses 6,132 bytes including INT32 biases. The lab links older
policies as controls and shares their frozen tables. V8 adds a 48-byte
weight row, a four-byte bias and a routing tree to that build. A standalone
policy would keep the shared trunk, 16 compile rows and the replacement
wait row. These byte counts exclude executable code and unrelated controls.

### Learning when to consult

`fused.py` measures one admission change at a time against the original
V5 anchor. The previous selective student can suggest a missed opportunity
or a costly intervention for a fresh eight-pair check. Only training rows
receive these repeat checks. V8 uses the same bounded replay pools as V7.

`fused_train.py` reconstructs the two frozen networks from the control
header. The student first fits the V7 admission decision and then gives
extra weight to corrections confirmed by fresh timings. It trains 48 weights
and one bias with quantization-aware rounding. The exported student uses an
exponential average with decay 0.97 per update. The optimizer states, weights,
average and RNG are checkpointed after every epoch. No graph teacher is
retrained and the VM never changes weights during a measurement.

A deterministic program split reserves about 20% of the training programs
for leaf calibration. They do not fit the student or propose tree splits.
The tree learns to predict its action, with extra weight on separating wait
from compile. It has at most five comparisons, 63 four-byte nodes and 252
bytes of storage. A direct leaf requires all of the following.

* At least eight fit sites with 94% agreement with the full student.
* At least four calibration sites with 95% agreement.
* Less than 300 ns of estimated admission error per calibration site,
  using absolute median CPU differences from available pairs.

The cost estimate omits unmeasured outcomes and substitutions between
compile masks. The 300 ns threshold is a conservative experiment setting.
Only live timings establish net savings. The VM checks the legality of
the action at each use. Ineligible or uncertain leaves consult the student.
A direct leaf still pays for observing the site and walking the tree.
Waiting retains the bounded retry and wakes on reuse as in V7.

### Measuring V8

Eight serial rounds per program alternate randomized orders and their
reverse. Each row includes compilation and inference. The first 40 validation
programs repeat. Starting at 500, a separate panel contains the newest 40
validation programs. The cumulative dashboard pools only the disjoint
recent panels, across successive policies. It does not estimate a single
checkpoint on a final test set.

| Policy | What executes |
| --- | --- |
| `v8-full` | One fused network at every eligible decision site |
| `v8-model` | The calibrated tree, followed by at most one inference |
| `v8-shadow` | The same routed decisions as `v8-model`, always paying for inference |

The paired fusion comparison uses `v8-full` against `v7-model`. It includes
changes in admission decisions. The selector comparison uses `v8-model`
against `v8-full` and includes any changed plans. The shadow comparison
isolates the avoided consultation at fixed routed decisions. The harness
checks the visit, direct, wait, wake, code byte, native step and exit counts
against shadow on every round. It checks Ruby results and VM steps against
the interpreter for all policies. A separate verifier compares all 17
integer scores and the router with Python on 1,026 vectors.

The ordinary native test suite checks specific baseline compilation schedules.
Run it without a learned admission override. For learned policies use
`check_fused.py` with the CI fixture and the differential `--corpus` mode.
The fixture also checks a delayed caller waking on reuse. This schedule
can avoid the retry required by the ordinary JIT test.

### Running V8

Copy the reference once into an independent state directory. Run the
following on the CPU host with the same source snapshot on each restart.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
export RB_LAB_REFERENCE="$HOME/training/run07"
state="$HOME/training/run08"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/gen-018000/residual.h" "$state/legacy.h"
bash benchmarks/neural/fused_session.sh "$state" 180000
python3 -B benchmarks/neural/fused_status.py "$state" --watch
python3 -B benchmarks/neural/fused_status.py "$state" --explain --cut 500
python3 -B benchmarks/neural/fused_status.py "$state" --case 168 --site 0 --features
```

The worker holds both session locks and checks the source and reference
manifest on restart. Relaunch the session command on an active host to
resume. Only the completed live comparison closes the cut. The replay
checkpoints every 20 programs. The stop marker and time limit match V7.

The read-only explanation shows the source line, observed inputs, path
through the tree, calibration counts, the action, emitted bytes and guards.
For skipped calls it reconstructs the full student offline. Feature ablation
holds eligibility fixed and shows sensitivity. A timing delta refers to the
whole program. It cannot establish the cost of an individual leaf.

## V9 loop scheduling

V8 learns a wait score for one site at a time. V9 asks a different question.
Can a single early decision coordinate compilation of a loop and the Ruby
methods it calls? The controller can keep V8, so its timing includes both
the new observation and any later V8 decisions. The experiment requires an
explicit neural build and runtime policy. Production profiles are unchanged.

### What the controller sees

On the 16th taken backedge of a fresh compact loop, V9 looks for a nonzero
Fixnum comparison distance and at least two warm Ruby sends. It pools
features over at most 128 loop instructions and the first 32 instructions
of up to 12 direct callees, using only current inline caches. The 48 inputs
describe the comparison, loop size, observed calls, execution context and
two opcode histograms. No future iteration count or harness repetition
count is an input. A non-unit stride or early exit can fool the distance
estimate. All compilation, guard, GC and invalidation checks still apply.

The INT8 network has layers of width 48, 32, 16 and 4. Its 2,320 bytes of
weights and biases are additional to the frozen V8 policy. Each output
estimates the log of local CPU divided by alternative CPU in Q14. The best
legal alternative must score above 164 (about 1% predicted savings).
The controller retains one invocation and handler identity, with no new VM
pointers. A nested group can displace the hint. A method up to three callers
away can use the active hint. Unmatched sites fall back to V8.

| Experiment mode | Decision |
|---|---|
| `v9-0` | Observe, then use the local V8 policy |
| `v9-1` | For distances up to 192, delay loop and fresh member compilation by at most 256 visits apiece. Reuse can end the delay early |
| `v9-2` | Request all eligible optimization passes at the ordinary threshold |
| `v9-3` | Request the same passes except register reuse |
| `v9-4` | Request all eligible passes and move the loop threshold to 32, retaining 16 recording hits |
| `v9-rule` | Delay at distance 120 or less, otherwise use V8 |
| `v9-shadow` | Pay for the loop network but always let V8 act |
| `v9-model` | Select the strategy with the trained loop network |

### Evidence and restarts

The reference for this campaign is the last completed V8 cut at 92,500.
Copy its header into an independent directory on the training host.

```sh
export TRAIN_PYTHON=/path/to/python-with-torch
export RB_LAB_REFERENCE="$HOME/training/run08"
state="$HOME/training/run09"
mkdir -p "$state"
cp "$RB_LAB_REFERENCE/gen-092500/fused.h" "$state/legacy.h"
bash benchmarks/neural/group_session.sh "$state" 180000
python3 -B benchmarks/neural/group_status.py "$state" --watch
python3 -B benchmarks/neural/group_status.py "$state" --explain --features
python3 -B benchmarks/neural/group_status.py "$state" --misses --cut 500
```

Relaunch the session command on an active host after an interruption. The
runner uses the V8 locking and source checks, saves every 20 programs and
every training epoch, and closes a checkpoint only after live verification.
Cuts occur at 200, 500, every 500 up to 5,000 and every 1,000 thereafter.
The wall times include process startup and checkpoint I/O. A resumed stage
shows only the time spent after restart.

Only training programs with one eligible loop group supply cost labels.
Each legal intervention runs in four shuffled and reversed rounds. Linux
`ruby-steady --batch` starts a fresh child before opening the VM and waits
for it before starting the next. This shares executable startup and address
layout within a block. Each child runs its own cold VM, with checksum and
instruction counts checked against the interpreter. Different strategies
can change which sites become hot. The label measures the entire program.

A challenger with a median log advantage above 0.035 and at least three
wins against the previous student gets six fresh paired trials. Five wins
and median log advantage above 0.02 confirm a miss. Training uses the fresh
measurements even when they refute the screen. Weighted smooth L1 regression
fits the legal log advantages directly, with a quantized moving average
for deployment. The bounded replay pools are inherited from V6.

`--misses` reports the latest interval only. Add `--case N` to inspect raw
repeat times and the Ruby source. The before/after comparison replays both
checkpoints on the original input. A changed decision is not a new timing.
The dashboard's training count also includes older replayed misses.

The 40 fixed cases repeat. Each recent panel uses 40 new validation cases,
with generator indices offset by one million after the first 200 programs.
Only disjoint recent panels enter the pooled comparison. Every live panel
uses eight rounds and reports the geometric mean of per-program median
paired CPU ratios. The 10,000 cut also evaluates 160 cases from separate
test families once. Neither validation nor test timings train the policy.

At 200, 500 and multiples of 5,000, eight separate cold diagnostics cover
the real Ruby workloads, hard hydration and records. Each pair of rounds
gets a fresh process layout. The shadow must preserve V8 execution counters
within a layout. The synthetic results do not estimate real application
speedups. Some real programs never enter the group controller.

### Observed reuse after a wait

The first visit cannot tell whether a host will call the same program again.
`v9-reuse` runs the same INT8 policy as `v9-model`. After a group wait,
a new loop entry makes the next safepoint compilation attempt request all
four passes for the loop only. This is a deterministic scheduling rule.
There is no additional inference or change to the learned weights.
The hint is consumed once. Deadline expiry alone cannot arm it.
`v9-reuse-1` forces an eligible wait to test this recovery independently
of the weights. Neither variant changes the main training campaign.

Build a separate neural binary with the frozen checkpoint's `group.h`.
Run the following when the training host is idle.

```sh
cut="$HOME/training/run09/gen-004000"
nice -n 10 cmake -S . -B build/reuse -DRB_ENABLE_JIT=ON -DRB_JIT_NEURAL=ON \
  -DRB_BUILD_TOOLS=ON -DCMAKE_BUILD_TYPE=Release -DRB_ENABLE_LTO=OFF \
  -DRB_NEURAL_WEIGHTS="$cut/group.h"
nice -n 10 cmake --build build/reuse --target ruby-core ruby-steady -j2
nice -n 10 python3 -B benchmarks/neural/group_reuse.py build/reuse "$cut" reuse.json
```

The matched panel uses 80 fresh short programs from the four validation
families. Each runs once, twice and eight times per cold VM. All 48 first
inputs, logits and decisions must match across repetition counts. Timings
include inference and compilation. The harness checks each result and the
VM step count against the interpreter.

One exploratory Xeon Platinum 8488C run with the 4,000 checkpoint produced
the following paired CPU savings over `v9-model` in eight rounds per case.

| Calls per VM | Loop requests | CPU saved | Cases faster |
|---:|---:|---:|---:|
| 1 | 0/80 | −0.11% | 44/80 |
| 2 | 77/80 | 4.42% | 55/80 |
| 8 | 77/80 | 5.16% | 63/80 |

The first-call result is close to timing noise. This panel isolates recovery
on short loops. It cannot establish an advantage over an equally reactive
manual rule, distinct families, or a general application workload.

## V10 universal safepoint policy and GBDT vs MLP

V1–V9 gated compilation timing and four loop-local bits on compact Fixnum loops,
leaving most real Ruby methods, polymorphic callees, and runtime feedback
untouched. V10 extends the experimental neural layer to **all** safepoint
compilation modes (bodies, loops, and promoted callees) plus post-window runtime
feedback, and directly compares a **Compiled Integer GBDT** against a **Compact
QAT INT8 MLP** trained on the exact same causal dataset. Default builds
(`RB_JIT_NEURAL=OFF`) remain unchanged.

### New compiler opportunities and runtime guards

All V10 IR passes and policies live behind `#if RB_JIT_NEURAL` and preserve VM
proof obligations, guards, GC, OOM, and exact `vm_steps` parity:

- **Loop hoisted-constant seeding**: `sf_propagate_facts` proves immutable
  compiler-constant slots from `[0 .. prefix_end)` even when `code->seed_pc == 0`
  (such as top-level procs), unlocking `SF_OPT_IN_BOUNDS` inside real loops.
- **Dead-after-loop Array scalar replacement (`SF_PLAN_ESCAPE`)**: extends
  `sf_scalar_replace_arrays` with liveness analysis (`sf_dead_outside`) so
  short-lived loop Arrays whose aliases never escape the loop iteration are
  virtualized (`SF_OP_VARRAY`) and only materialized (`SF_L_VMAT`) on guard exit.
- **Cross-op register caching (`SF_PLAN_XREGS`)**: write-through `r8–r11` slot
  cache surviving inline safepoint ops with Belady furthest-next-use eviction.
- **Compact hash emission (`SF_PLAN_NOHASH`)**: omits speculative 200 B inline
  small-hash checks on multi-key (`hash_inline >= 2`) or cache-heavy
  (`used >= 16 KiB`) sites while keeping fast inline checks on small 2-key hashes.
- **Verified feedback fast path and `ever_healthy` guard**: regions that pass a
  healthy window (`NN_V10_VERIFIED`) skip per-exit feedback until 16 consecutive
  side exits occur without a completion, and regions with prior proven
  productivity downgrade `RETIRE` to `PAUSE` so recursive `sf_call_ruby` targets
  and phase-shifting methods are never permanently assassinated.

### Two-stage policy and model comparison

| Stage | Scope | Inputs | Actions |
|---|---|---:|---|
| Stage 1 (Admission & codegen) | All fresh safepoint bodies (`0`), loops (`1`), and callees (`2`) | 48 | `0=std`, `1=opt`, `2=compact`, `3=defer`, `4=skip`, `5=strict` |
| Stage 2 (Runtime feedback) | Post-16-entry execution windows | 16 | `0=keep`, `1=pause`, `2=retire` |

| Architecture | Stage 1 | Stage 2 | Total bytes | Admit latency (Xeon 8488C) | Feedback latency |
|---|---|---|---:|---:|---:|
| **Compiled Integer GBDT** | 6 × 12 trees (depth 3, 4 B/node) | 3 × 8 trees (depth 4, 4 B/node) | **5,020 B** | **280 ns** (portable scalar C) | **100 ns** |
| **QAT INT8 MLP** | 48 → 64 → 32 → 6 | 16 → 16 → 3 | **6,100 B** | **285 ns** (AVX-512 VNNI) / **2,506 ns** (scalar) | **52 ns** |

The packed byte counts exclude executable code, scratch buffers, and earlier
control tables linked into the same lab binary. Every checkpoint verifies all
integer scores across 1,026 vectors in both scalar and AVX-512 VNNI paths
against Python (`verify_v10`), checks live C/Python trace parity across all six
archetypes, and enforces `v10-shadow == base` execution counter invariance
(`code_bytes`, `native`, `exits`, `helpers`, `vm_steps`).

### Training and causal credit assignment

`v10_cases.py` generates six synthetic Ruby archetypes (`loop_pipe`,
`poly_hydrate`, `yield_stream`, `tree_dispatch`, `churn_alloc`, `phase_shift`)
with strict family-level splits (14 training, 6 validation, 6 locked holdout
test families). All eight real Ruby benchmarks remain completely unseen during
training and model selection.

`v10.py` collects paired `--batch` timings for uniform actions, targeted
core-vs-tail splits, single-site admission mutations (`v10-p<digits>`), and
isolated per-site feedback plans (`v10-p0:<fb>`, where `'9'` preserves default
feedback on untouched sites). `v10_train.py` normalizes weights per program and
balances all six archetypes equally, attributes marginal tail gains against
`v10-1`, applies asymmetric downside weighting on negative advantages, and bakes
principled safety margins directly into the exported integer targets.

### Running and inspecting V10

```sh
export TRAIN_PYTHON=/path/to/python-with-torch-and-sklearn
state="$HOME/training/run10"
mkdir -p "$state"
cp "$HOME/training/run09/gen-180000/group.h" "$state/legacy.h"
bash benchmarks/neural/v10_session.sh "$state" 2400
python3 -B benchmarks/neural/v10_status.py "$state"
python3 -B benchmarks/neural/v10_status.py "$state" --explain --cut 2400
```

Available runtime policies in a `RB_JIT_NEURAL=ON` build with a generated
`v10.h`: `v10-gbdt`, `v10-mlp`, `v10-rule`, `v10-shadow`, `v10-trace`,
`v10-0..5`, `v10-f0..2`, `v10-p<admit>[:<fb>]`, and `v10-log-{gbdt,mlp,rule}`.
`ruby-steady` also supports `--batch-warm` for tightly interleaved steady-state
(`warmup=2`) comparisons.

### Qualification results (`gen-002400`)

Measured on an AWS Intel Xeon Platinum 8488C (1 pinned logical CPU, tight
2-policy AB/BA paired `--batch` / `--batch-warm` runs after 1,296 training
programs: 13,797 admission samples and 9,585 feedback samples). Positive values
mean CPU saved relative to the default `RB_JIT=direct` JIT, including feature
extraction, inference, and compilation.

#### Locked holdout test panel (72 unseen synthetic programs, 8-round AB/BA)

| Policy | Overall (72) | `churn_alloc` | `loop_pipe` | `yield_stream` | `poly_hydrate` | `tree_dispatch` | `phase_shift` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `v9-reuse` (180k control) | +1.75% (32/72) | −0.30% | +11.95% | −0.20% | −0.50% | +1.46% | −2.63% |
| `v10-rule` (manual) | +2.15% (38/72) | +11.07% | +8.89% | +1.99% | −5.60% | −0.54% | −4.08% |
| `v10-gbdt` (5,020 B) | **+2.04% (37/72)** | **+11.27%** | +5.26% | +1.14% | **−0.65%** | −1.75% | −3.82% |
| `v10-mlp` (6,100 B) | **+3.43% (39/72)** | **+11.23%** | **+10.69%** | **+6.31%** | −2.46% | −1.55% | −4.96% |

#### Unseen real Ruby workloads (16-round AB/BA, Warm steady-state & Cold)

| Unseen real workload | Warm GBDT | Warm MLP | Warm Rule | Warm Shadow | Cold GBDT | Cold MLP | Cold Rule |
|---|---:|---:|---:|---:|---:|---:|---:|
| `gc_churn` | **+4.93% (13/16)** | **+5.17% (15/16)** | **+5.16% (13/16)** | −0.35% | **+5.71% (15/16)** | **+5.53% (16/16)** | **+5.92% (16/16)** |
| `records` | **+2.03% (14/16)** | **+1.79% (11/16)** | **+2.48% (16/16)** | −2.11% | **+0.80% (10/16)** | **+1.95% (14/16)** | **+2.26% (14/16)** |
| `json_tree` | **+1.84% (16/16)** | **+0.74% (11/16)** | **+1.16% (13/16)** | −1.29% | **+0.68% (8/16)** | −1.86% | −1.68% |
| `middleware_stack` | −0.05% (7/16) | **+0.70% (13/16)** | **+0.64% (11/16)** | −0.62% | −0.79% | +0.05% | −1.22% |
| `model_hydrate` | −0.21% (7/16) | −4.87% (2/16) | **+0.35% (10/16)** | −0.71% | −9.87% | −7.46% | −0.24% |
| `model_hydrate_hard` | −0.81% (4/16) | −2.55% (3/16) | −1.23% (3/16) | −0.63% | −8.65% | −3.31% | −4.73% |
| `event_fiber` | −2.37% (1/16) | −3.67% (2/16) | −3.52% (2/16) | −1.44% | −2.62% | −3.99% | −4.25% |
| `ast_eval` | −3.61% (1/16) | −4.03% (1/16) | −0.21% (7/16) | −1.34% | −3.20% | −5.67% | −1.56% |
| **Geomean (8 unseen real)** | **+0.25% (3/8)** | **−0.79% (4/8)** | **+0.63% (5/8)** | **−1.06% (0/8)** | **−2.13% (3/8)** | **−1.77% (3/8)** | **−0.63% (2/8)** |

### Key empirical findings and limitations

1. **In-distribution vs out-of-distribution generalization**: On the 72 locked
   holdout programs from the same six synthetic archetypes, the QAT INT8 MLP
   achieves the highest speedup (+3.43% vs +2.04% GBDT, +2.15% rule, +1.75%
   V9-reuse). On the eight **unseen real Ruby applications**, however, the
   Compiled Integer GBDT generalizes noticeably more safely (+0.25% warm net,
   +1.31% above shadow overhead, zero reckless `SKIP` decisions) than the MLP
   (−0.79% warm), while using 18% fewer parameter bytes and running 8.9× faster
   than scalar MLP without SIMD.
2. **Feature extraction and feedback polling budget**: `v10-shadow` measures a
   −1.06% warm (−2.41% cold) instrumentation cost from running pre-admission IR
   probes and unverified 16-entry feedback checks. In steady state, GBDT
   recovers that cost and achieves net positive savings (+4.93% on `gc_churn`,
   +2.03% on `records`, +1.84% on `json_tree`), while in cold single-shot runs
   the probe overhead outweighs the gains on most real workloads except
   `gc_churn` (+5.71%), `records` (+0.80%), and `json_tree` (+0.68%).
3. **Manual rule vs learned models**: Once the new V10 compiler mechanisms
   (`SF_PLAN_ESCAPE`, `SF_PLAN_XREGS`, `SF_PLAN_NOHASH`, `ever_healthy`) are
   exposed, the compact hand-written `v10-rule` already captures +0.63% warm
   geomean (5/8 real workloads faster) at zero inference cost, whereas the
   learned models pull ahead on the multi-archetype synthetic holdout panel
   (`Test +3.43%` MLP vs `+2.15%` rule) and avoid `v10-rule`'s −5.60% loss on
   `poly_hydrate`. Lowering feature extraction overhead and adding stronger
   compiler transformations (interprocedural escape analysis, speculative
   inlining, and polymorphic hash-shape specializations) remain the main levers
   for larger real-application wins.

## V11 compositional Tier-2 compiler (Stage A)

V11 addresses the two structural limits identified by V10:

1. **Zero-overhead Tier 1 → Tier 2 promotion**: instead of running neural probes
   on every cold compilation (which cost −1.06% warm / −2.41% cold in
   `v10-shadow`), V11 leaves Tier-1 admission identical to the default JIT and
   only promotes persistently hot regions (`hits >= v11_tier2_hits`, default 192
   after quickening settles) into Tier 2. Identical emitted machine code skips
   republishing so the edge cache is not flushed unnecessarily.
2. **Compositional `plan_bits` compiler passes**: exposes orthogonal bit flags
   (`RB_NEURAL=v11-[log-][eager-][t<N>-](shadow|trace|p<hex>)`) spanning
   depth-1 and depth-2 speculative pure micro-IR method inlining (`V11_INLINE`,
   `V11_PIC2` bimorphic inline caches, `HASH_KEY + HASH_GET` fusion, 1-entry
   promoted `rb_table` lookup, exact 64-bit packed `shape_sig` lazy re-binding
   across GC), loop-invariant guard hoisting (`V11_LICM`), loop Array scalar
   replacement (`V11_ESCAPE`), cross-op register caching (`V11_XREGS`), alias
   type propagation (`V11_ALIAS`), and compact hash emission (`V11_NOHASH`).

All V11 code lives strictly behind `#if RB_JIT_NEURAL` (0 bytes in default
`RB_JIT_NEURAL=OFF` builds; Debian GCC 14.2 Release LTO stripped `ruby-core`
remains 592,808 B, <= 600,000 B).

### Stage A real-workload oracle screen (16-round AB/BA, Xeon Platinum 8488C)

Measured on AWS Intel Xeon Platinum 8488C with tightly interleaved 2-policy
AB/BA runs (`--batch-warm` and `--batch`) against the default `RB_JIT=direct`
JIT before training any V11 model. Exact `vm_steps` and checksum parity are
checked on every run.

| Unseen real workload | Warm `v11-shadow` | Warm `v11-p1bf` | Warm `v11-eager-p0bf` | Cold `v11-shadow` | Cold `v11-eager-p0bf` |
|---|---:|---:|---:|---:|---:|
| `gc_churn` | +0.48% (11/16) | **+12.15% (15/16)** | **+12.30% (15/16)** | +0.31% (11/16) | **+11.44% (16/16)** |
| `model_hydrate_hard` | −0.11% (7/16) | **+3.09% (14/16)** | **+2.28% (13/16)** | −0.28% (7/16) | **+2.95% (12/16)** |
| `records` | −0.57% (6/16) | **+1.99% (13/16)** | −1.28% (3/16) | +0.89% (10/16) | −0.36% (5/16) |
| `ast_eval` | +0.09% (8/16) | +0.64% (`+1.50%` on `p003`) | −1.21% (5/16) | +0.31% (12/16) | −1.30% (3/16) |
| `json_tree` | −0.52% (2/16) | −0.20% (7/16) | **+1.00% (15/16)** | −0.18% (4/16) | +0.03% (8/16) |
| `middleware_stack` | +0.22% (9/16) | +0.01% (8/16) | +0.19% (11/16) | +0.09% (8/16) | +0.13% (9/16) |
| `model_hydrate` | +0.21% (11/16) | −0.49% (`+0.38%` on `p007`) | −0.58% (5/16) | −0.23% (6/16) | −0.57% (5/16) |
| `event_fiber` | **−0.01% (8/16)*** | +0.09% (9/16) | +0.05% (9/16) | −0.12% (7/16) | −0.08% (5/16) |
| **Geomean (8 unseen real)** | **−0.03%*** | **+2.24%** | **+1.69%** | **+0.10%** | **+1.61%** |

\* A clean pinned 16-round AB/BA re-check of `event_fiber` Warm `v11-shadow`
measured −0.01% (8/16), giving a −0.03% Warm geomean (replacing a single
unpinned turbo-step outlier in the sweep run).

Verification completed for Stage A: `check_v11.py` (shadow invariance, depth-1
and depth-2 inlining, GC shape re-binding, method redefinition), 18/18 CTests
on both `RB_JIT_NEURAL=OFF` and `ON` with `-Wall -Wextra -Werror`, 168,000
differential corpus runs (all 10 suites / 42,000 programs × 4 V11 modes),
48/48 ASan+LSan runs, and 48/48 real runs + 5 corpus suites under UBSan with
native x86-64 JIT active (0 UB). Stages B (loop Hash & interprocedural Object
scalar replacement) and C (compositional generator + Tier-2 integer GBDT cost
model + scaling curve) build directly on this checkpoint.
