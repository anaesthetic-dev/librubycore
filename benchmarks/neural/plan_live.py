"""Live V5 timing and separate, untimed compiler and policy diagnostics."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import statistics
import tempfile

from lab import measure, save
from plan import BITS, DIGITS, logits, options
from plan_verify import verify
from wide import LIVES, records, timed
from wide_live import compare, summarize

POLICIES = ("base", "wide-rule", "wide-small", "v5-all", "v5-model")
FEATURES = (
    "length", "registers", "visits", "Ruby calls", "sends", "fields", "literals",
    "branches", "remaining span", "pages", "call sites", "loop",
    "log distance", "log distance /8", "distance /16", "locals", "constants",
    "handlers", "Start PC", "depth", "invocation", "hits log", "order",
    "cache used", "compilations", "retirements", "wakes", "GC cycles",
    "recent steps", "recent helpers", "recent exits", "iterations",
    "GET", "SET", "CONST", "IVAR_GET", "IVAR_SET", "Array", "Hash", "arithmetic",
    "division and bit ops", "comparison", "Array operations", "String operations",
    "Hash operations", "integer branches", "MOVE", "other",
)
COUNTERS = ("code_bytes", "helpers", "exits", "native", "nn_wakes")


def locate(source, line):
    # tools/steady.c inserts "\nproc do\n" immediately before the marker.
    if line > source.index("# measure")+1:
        line -= 2
    return dict(line=line, source=source[line-1].strip() if 0 < line <= len(source) else "")


def trace(build, path, row, policy, layers=None):
    path.write_text(row["source"])
    m, text = measure(build, path, row["checksum"], row["count"], "v5-log-"+policy)
    if m["vm_steps"] != row["steps"]:
        raise ValueError("debug execution diverged")
    sites = []
    src = row["source"].splitlines()
    for line in text.splitlines():
        words = line.split()
        if not words:
            continue
        if words[0] == "v5_site":
            index, key, pc, lineno, action, *rest = map(int, words[1:])
            x, scores = rest[:48], rest[48:]
            if index != len(sites) or len(x) != len(FEATURES):
                raise ValueError("malformed site trace")
            legal = options(x)
            if layers is not None and (scores != logits(layers, x) or
                                       action != max(legal, key=scores.__getitem__)):
                raise ValueError(f"live policy parity failure at site {index}")
            sites.append(dict(index=index, key=key, pc=pc, x=x, action=action, legal=legal,
                              scores=scores, ops=[], status="deferred" if action == 16 else "unknown",
                              **locate(src, lineno)))
        elif words[0] == "v5_emit":
            site = sites[int(words[1])]
            site["status"] = words[2]
            site.update(zip(("size", "guards", "inline_pc", "removed", "arrays", "assigned",
                             "forwarded", "fingerprint"), map(int, words[3:]), strict=True))
        elif words[0] == "v5_op":
            sites[int(words[1])]["ops"].append(dict(pc=int(words[2]), kind=words[4],
                                                   **locate(src, int(words[3]))))
    if not sites or len(sites) != m["nn_visits"] or any(s["status"] == "unknown" for s in sites):
        raise ValueError("missing policy or emitter trace")
    return dict(sites=sites, path=m["nn_path"], plan="".join(DIGITS[s["action"]] for s in sites),
                counters={key: m[key] for key in COUNTERS})


def sensitivity(site, layers, other):
    """Change one encoded input at a time, holding the action mask fixed."""
    a, x, scores = site["action"], site["x"], site["scores"]
    margin = scores[a] - scores[other]
    result = []
    for i, v in enumerate(x):
        if not v:
            continue
        altered = x.copy()
        altered[i] = 0
        s = logits(layers, altered)
        effect = margin - (s[a]-s[other])
        if effect:
            result.append(dict(feature=FEATURES[i], value=v, effect=effect,
                               changes=max(site["legal"], key=s.__getitem__) != a))
    return sorted(result, key=lambda r: -abs(r["effect"]))[:5]


def changed(site, base):
    if site["status"] != "published" or base["status"] != "published":
        return []
    return [bit for bit, active in (
        (1, site["inline_pc"] >= 0), (2, site["removed"] > 0),
        (4, site["arrays"] > base["arrays"]), (8, site["forwarded"] > 0)) if active]


def rerun(build, row, path, plan, signature):
    metrics = timed(build, path, row, "v5-"+plan)
    if metrics["nn_visits"] != len(plan) or metrics["nn_path"] != signature:
        return None
    return metrics["cpu_ms"]


def intervention(build, path, row, record, index, alt, layers, rounds=8, reverse=False):
    """Paired AB/BA with just one site changed, excluding inference and logging."""
    a = record["plan"]
    b = a[:index]+DIGITS[alt]+a[index+1:]
    other = trace(build, path, row, b)
    if other["path"] != record["path"] or other["plan"] != b:
        return None
    site = record["sites"][index]
    alt_site = other["sites"][index]
    if site["status"] == alt_site["status"] == "published" and (
            site["fingerprint"] == alt_site["fingerprint"]):
        return dict(site=index, alternative=alt, identical=True, alt_site=alt_site)
    samples = []
    for k in range(rounds):
        order = (a, b) if k%2 == int(reverse) else (b, a)
        t = {p: rerun(build, row, path, p, record["path"]) for p in order}
        if None in t.values():
            return None
        samples.append([t[a], t[b]])
    delta = [100*(1-y/x) for x, y in samples]
    halves = [statistics.median(d) for d in (delta[:rounds//2], delta[rounds//2:])]
    return dict(site=index, alternative=alt, savings=statistics.median(delta), halves=halves,
                wins=sum(d > 0 for d in delta), samples=samples,
                alt_site=other["sites"][index], counters=other["counters"],
                sensitivity=sensitivity(site, layers, alt))


def explain(build, path, row, model, normal, teacher):
    result = trace(build, path, row, "model", model)
    result.update(index=row["index"], family=row["family"], lifetime=row["lifetime"],
                  steps=row["steps"], checksum=row["checksum"], interventions=[], discarded=0)
    if len(result["plan"]) > 32 or result["path"] != row["path"] or normal["path"] != row["path"]:
        result["skip"] = "changed site order"
        return result
    for i, (site, original) in enumerate(zip(result["sites"], normal["sites"], strict=True)):
        site["applied"] = changed(site, original)
        site["unchanged"] = (site["status"] == original["status"] == "published" and
                             site["fingerprint"] == original["fingerprint"])
        site["teacher"] = teacher[i]
        site["reference_x"] = row["x"][i]
        site["original"] = {k: v for k, v in original.items() if k not in ("x", "scores", "legal")}
        runner = max((a for a in site["legal"] if a != site["action"]), key=site["scores"].__getitem__)
        site["runner"] = runner
    return result


def investigate(build, path, row, result, layers):
    # Select on the live screen. Confirm on fresh, paired samples. Test the
    # manual decision, teacher, nearest competitor and single-bit removals.
    for site in result["sites"]:
        a = site["action"]
        manual = 16 if 16 in site["legal"] else 0
        choices = [manual, site["teacher"], site["runner"]]
        if a != 16:
            choices.extend(a ^ bit for bit, _ in BITS)
        seen = {a}
        for alt in choices:
            if alt in seen or alt not in site["legal"]:
                continue
            seen.add(alt)
            trial = intervention(build, row=row, path=path, record=result, index=site["index"],
                                 alt=alt, layers=layers)
            if trial:
                result["interventions"].append(trial)
            else:
                result["discarded"] += 1
            if len(seen) >= 4:
                break


def promising(t):
    return "samples" in t and t["wins"] >= 7 and min(t["halves"]) > 1


def confirm(build, path, row, result, layers):
    # Choose once on the screen, then use 12 fresh pairs and the opposite
    # starting order. Retain failures too. No search on the confirmation data.
    selected = max((t for t in result["interventions"] if promising(t)),
                   key=lambda t: t["savings"], default=None)
    if selected is not None:
        check = intervention(build, path, row, result, selected["site"], selected["alternative"],
                             layers, rounds=12, reverse=True)
        if check and "samples" in check:
            selected["confirmation"] = {key: check[key] for key in ("samples", "wins", "halves", "savings")}


def check(build, root, goal):
    folder = root/f"gen-{goal:06}"
    layers = json.loads((folder/"plan_models.json").read_text())["plan"]
    critic = json.loads((folder/"critic.json").read_text())
    speeds = verify(build, folder)
    rows = list(records(root, goal, "validation"))
    anchor = [r for r in rows if r["index"] < 200]
    recent = [r for r in rows if r["index"] >= 200][-40:]
    if not anchor or set(r["lifetime"] for r in anchor) != set(LIVES):
        raise ValueError("missing validation anchor")
    results, details = [], {}
    counts = Counter()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/"sample.rb"
        for row in anchor + recent:
            results.append(compare(build, row, path, POLICIES))
        # No tracing, ablation or selection in the timed comparisons above.
        for row, sample in zip(anchor+recent, results, strict=True):
            key = str(row["index"])
            normal = trace(build, path, row, "0"*len(row["x"]))
            info = explain(build, path, row, layers, normal, critic[key]["teacher"])
            details[key] = info
            t = sample["times"]
            info["saving"] = 100*(1-statistics.median(a/b for a, b in zip(t["v5-model"], t["base"])))
            for site in info["sites"]:
                counts[site["status"]] += 1
                if "applied" not in site:
                    continue
                for bit, name in BITS:
                    if site["action"] & bit:
                        counts["asked_"+name] += 1
                        counts["used_"+name] += int(bit in site["applied"])
                if site["x"] == site["reference_x"]:
                    counts["comparable"] += 1
                    counts["disagree"] += int(site["teacher"] != site["action"])
        investigated = []
        for group in (anchor, recent):
            candidates = [r for r in group if not details[str(r["index"])].get("skip")]
            for row in sorted(candidates, key=lambda r: details[str(r["index"])]["saving"])[:2]:
                investigate(build, path, row, details[str(row["index"])], layers)
                investigated.append(row)
        for row in investigated:
            confirm(build, path, row, details[str(row["index"])], layers)
    save(folder/"debug.json", details)
    save(folder/"live.json", dict(n=len(anchor), cpu_ns=speeds, diagnostics=counts,
                                 anchor=summarize(results[:len(anchor)], POLICIES),
                                 recent=summarize(results[len(anchor):], POLICIES) if recent else {},
                                 rows=results))
    print(f"live={goal} anchor={len(anchor)} recent={len(recent)} ns={speeds}", flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser()
    cli.add_argument("build", type=Path)
    cli.add_argument("root", type=Path)
    cli.add_argument("goal", type=int)
    args = cli.parse_args()
    os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
    check(args.build, args.root, args.goal)
