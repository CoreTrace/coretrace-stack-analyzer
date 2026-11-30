#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Time and memory of the CI self-analysis (scripts/ci/run_code_analysis.py), under Linux.

Usage: measure.py --out DIR --reps N --deadline-min M --variant NAME=ANALYZER[,ARGUMENT...] ...

Each run is the Self-analysis step of ci.yml, from /work/main and on its sources, with the analyzer
of the variant and its analyzer arguments, in a scope of its own (limited.sh: 4 CPUs, 6 GiB, no
swap). A variant runs twice in a row: "cold" once .cache is removed, then "warm" on the cross-TU
summaries that the cold run left in .cache/resource-lifetime. One row of DIR/runs.csv per run:
  real_s       wall time of the run, systemd-run included
  cpu_s        user and system time of every process of the run, from wait4()
  peak_mb      highest memory charged to the scope (memory.peak): every process at once, and the
               files that the run wrote
  anon_mb      highest anonymous memory of the scope's processes together (memory.stat)
  tasks        highest number of threads in the scope (pids.current)
  cache_files  files in .cache/resource-lifetime after the run
  digest       of the diagnostics, without their order or their ids
The scope is sampled every 10 ms. The variants rotate from one repetition to the next. Stops before
a variant once the deadline has passed, and at the first failed run.
"""
import argparse
import csv
import hashlib
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = "/work/main"
CACHE = os.path.join(ROOT, ".cache")
FIELDS = ["rep", "variant", "cache", "exit", "real_s", "cpu_s", "peak_mb", "anon_mb", "tasks",
          "files", "chunks", "errors", "warnings", "infos", "cache_files", "diagnostics", "digest"]
RUNNING = re.compile(r"^Running analyzer on (\d+) file\(s\) across (\d+) job\(s\)\.$", re.M)
FINDINGS = re.compile(r"^Findings summary: errors=(\d+), warnings=(\d+), infos=(\d+)$", re.M)


def digest(path):
    diagnostics = sorted(json.dumps({k: v for k, v in d.items() if k != "id"}, sort_keys=True)
                         for d in json.load(open(path))["diagnostics"])
    return hashlib.sha256(json.dumps(diagnostics).encode()).hexdigest()[:12], len(diagnostics)


def watch(directory, done, highest):
    """Samples the scope of the run until it ends: its anonymous memory and its threads."""
    marker = os.path.join(directory, "cgroup")
    cgroup = ""
    while not cgroup.endswith("\n"):
        if done.is_set():
            return
        time.sleep(0.002)
        try:
            cgroup = open(marker).read()
        except OSError:
            pass
    cgroup = cgroup.strip()
    while not done.is_set():
        try:
            stat = open(cgroup + "/memory.stat").read()
        except OSError:
            return  # the scope is gone
        anon = re.search(r"^anon (\d+)$", stat, re.M)
        if anon:
            highest["anon"] = max(highest["anon"], int(anon.group(1)))
            highest["samples"] += 1
        try:
            highest["tasks"] = max(highest["tasks"], int(open(cgroup + "/pids.current").read()))
        except (OSError, ValueError):
            pass  # no count of threads in this scope: the column stays at 0
        time.sleep(0.01)


def run_once(analyzer, arguments, directory):
    shutil.rmtree(directory, ignore_errors=True)
    os.makedirs(directory)
    command = [os.path.join(HERE, "limited.sh"), os.path.join(HERE, "in-scope.sh"), directory, ROOT,
               "python3", "scripts/ci/run_code_analysis.py",
               "--analyzer", analyzer,
               "--compdb", "build/compile_commands.json",
               "--exclude", "build/_deps/",
               "--base-dir", ROOT,
               "--sarif-out", os.path.join(directory, "self-analysis.sarif"),
               "--json-out", os.path.join(directory, "self-analysis.json"),
               "--fail-on", "error",
               "--analyzer-arg=--analysis-profile=fast",
               "--analyzer-arg=--resource-model=models/resource-lifetime/generic.txt"]
    command += ["--analyzer-arg=" + argument for argument in arguments]
    highest = {"anon": 0, "tasks": 0, "samples": 0}
    done = threading.Event()
    watcher = threading.Thread(target=watch, args=(directory, done, highest))
    with open(os.path.join(directory, "output.txt"), "wb") as output:
        start = time.monotonic()
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT)
    watcher.start()
    _, status, usage = os.wait4(process.pid, 0)
    real = time.monotonic() - start
    process.returncode = os.waitstatus_to_exitcode(status)
    done.set()
    watcher.join()

    output = open(os.path.join(directory, "output.txt"), errors="replace").read()
    if process.returncode != 0:
        sys.exit("run failed (%s %s, exit %d):\n%s" % (
            analyzer, arguments, process.returncode, output[-4000:]))
    running, findings = RUNNING.search(output), FINDINGS.search(output)
    if not running or not findings or not highest["samples"]:
        sys.exit("an incomplete run (%d samples of the scope):\n%s" % (
            highest["samples"], output[-4000:]))
    peak = int(open(os.path.join(directory, "memory.peak")).read())
    summaries = os.path.join(CACHE, "resource-lifetime")
    row = dict(exit=process.returncode, real_s="%.2f" % real,
               cpu_s="%.2f" % (usage.ru_utime + usage.ru_stime),
               peak_mb="%.0f" % (peak / 2**20), anon_mb="%.0f" % (highest["anon"] / 2**20),
               tasks=highest["tasks"], files=running.group(1), chunks=running.group(2),
               errors=findings.group(1), warnings=findings.group(2), infos=findings.group(3),
               cache_files=len(os.listdir(summaries)) if os.path.isdir(summaries) else 0)
    row["digest"], row["diagnostics"] = digest(os.path.join(directory, "self-analysis.json"))
    return row


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--reps", type=int, required=True)
    parser.add_argument("--deadline-min", type=float, required=True)
    parser.add_argument("--variant", action="append", required=True)
    parser.add_argument("--scratch", default="/work/runs")
    args = parser.parse_args()

    began = time.monotonic()
    variants = []
    for spec in args.variant:
        name, rest = spec.split("=", 1)
        analyzer, *arguments = rest.split(",")
        variants.append((name, analyzer, arguments))
    os.makedirs(args.out, exist_ok=True)
    rows = []
    with open(os.path.join(args.out, "runs.csv"), "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=FIELDS)
        writer.writeheader()
        for rep in range(args.reps):
            shift = rep % len(variants)
            for name, analyzer, arguments in variants[shift:] + variants[:shift]:
                if time.monotonic() - began > args.deadline_min * 60:
                    print("DEADLINE passed: stopped before %s r%d" % (name, rep), flush=True)
                    return summarize(rows)
                shutil.rmtree(CACHE, ignore_errors=True)
                for cache in ("cold", "warm"):
                    directory = os.path.join(args.scratch, "%s-%s-r%d" % (name, cache, rep))
                    row = run_once(analyzer, arguments, directory)
                    row.update(rep=rep, variant=name, cache=cache)
                    writer.writerow(row)
                    f.flush()
                    rows.append(row)
                    # Keep the output of every run, and the reports of the first repetition only.
                    kept = os.path.join(args.out, "runs", os.path.basename(directory))
                    os.makedirs(kept, exist_ok=True)
                    shutil.copy(os.path.join(directory, "output.txt"), kept)
                    if rep == 0:
                        shutil.copy(os.path.join(directory, "self-analysis.json"), kept)
                        shutil.copy(os.path.join(directory, "self-analysis.sarif"), kept)
                    shutil.rmtree(directory, ignore_errors=True)
                    print("r%d %-8s %s: real %ss cpu %ss peak %sMB anon %sMB tasks %s, %s files "
                          "in %s chunks, %s summaries cached, %s (%s diagnostics, %s errors)" % (
                              rep, name, cache, row["real_s"], row["cpu_s"], row["peak_mb"],
                              row["anon_mb"], row["tasks"], row["files"], row["chunks"],
                              row["cache_files"], row["digest"], row["diagnostics"],
                              row["errors"]), flush=True)
    summarize(rows)


def summarize(rows):
    print("\nmedians (min..max of real_s):")
    cells = {}
    for row in rows:
        cells.setdefault((row["cache"], row["variant"]), []).append(row)
    for (cache, variant), runs in sorted(cells.items()):
        def median(field):
            return statistics.median(float(run[field]) for run in runs)
        reals = [float(run["real_s"]) for run in runs]
        print("%s %-8s n=%d real %6.2f (%.2f..%.2f) cpu %7.2f peak %5.0f anon %5.0f tasks %d" % (
            cache, variant, len(runs), median("real_s"), min(reals), max(reals), median("cpu_s"),
            median("peak_mb"), median("anon_mb"), max(int(run["tasks"]) for run in runs)))
    digests = {row["digest"] for row in rows}
    print("one set of diagnostics for every run: " + next(iter(digests)) if len(digests) == 1
          else "DIAGNOSTICS DIFFER: %s" % sorted(digests), flush=True)


if __name__ == "__main__":
    main()
