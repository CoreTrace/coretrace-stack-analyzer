#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The diagnostics that only one of two analyzers reports, on the same inputs.

Usage:
  compare.py --out DIR --a NAME=ANALYZER --b NAME=ANALYZER fixtures ROOT
  compare.py --out DIR --a NAME=ANALYZER --b NAME=ANALYZER project ROOT

fixtures: each source under ROOT/test, as run_test.py lists them, analyzed alone from ROOT with
--format=json. project: scripts/ci/run_code_analysis.py on ROOT/build/compile_commands.json, with
the arguments of the Self-analysis step of ci.yml, from an empty .cache.
A diagnostic is compared without its id, which follows its place in the report. DIR/<mode>.json
keeps the diagnostics that differ, whole.
"""
import argparse
import collections
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def canonical(diagnostics):
    return collections.Counter(
        json.dumps({k: v for k, v in d.items() if k != "id"}, sort_keys=True) for d in diagnostics)


def describe(text):
    d = json.loads(text)
    location = d.get("location", {})
    message = str(d.get("details", {}).get("message", "")).strip().splitlines()
    return "%s | %s | line %s | %s" % (
        d.get("ruleId"), location.get("function"), location.get("startLine"),
        message[0].strip()[:160] if message else "")


def analyze_file(analyzer, root, path):
    try:
        run = subprocess.run([analyzer, str(path), "--format=json"], cwd=root, timeout=300,
                             capture_output=True, text=True)
    except subprocess.TimeoutExpired:
        return None, "timeout"
    try:
        return json.loads(run.stdout)["diagnostics"], "exit %d" % run.returncode
    except (json.JSONDecodeError, KeyError):
        return None, "exit %d, no report" % run.returncode


def fixtures(root, a, b):
    test_dir = root / "test"
    sources = sorted(p for pattern in ("**/*.c", "**/*.cc", "**/*.cpp", "**/*.cxx")
                     for p in test_dir.glob(pattern)
                     if p.relative_to(test_dir).parts[0] != "unit")

    def both(path):
        return path, analyze_file(a, root, path), analyze_file(b, root, path)

    with ThreadPoolExecutor(max_workers=4) as pool:
        for path, (da, sa), (db, sb) in pool.map(both, sources):
            yield str(path.relative_to(root)), da, sa, db, sb


def project(root, a, b, out):
    def run(analyzer, name):
        shutil.rmtree(root / ".cache", ignore_errors=True)
        report = out / ("project-%s.json" % name)
        done = subprocess.run(
            ["python3", "scripts/ci/run_code_analysis.py", "--analyzer", analyzer,
             "--compdb", "build/compile_commands.json", "--exclude", "build/_deps/",
             "--base-dir", str(root), "--json-out", str(report),
             "--sarif-out", str(out / ("project-%s.sarif" % name)), "--fail-on", "none",
             "--analyzer-arg=--analysis-profile=fast",
             "--analyzer-arg=--resource-model=models/resource-lifetime/generic.txt"],
            cwd=root, capture_output=True, text=True)
        print(done.stdout[-600:], flush=True)
        try:
            return json.load(open(report))["diagnostics"], "exit %d" % done.returncode
        except (OSError, json.JSONDecodeError, KeyError):
            return None, "exit %d, no report" % done.returncode

    da, sa = run(a, "a")
    db, sb = run(b, "b")
    yield "the project of %s" % root, da, sa, db, sb


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--a", required=True)
    parser.add_argument("--b", required=True)
    parser.add_argument("mode", choices=("fixtures", "project"))
    parser.add_argument("root")
    args = parser.parse_args()
    out, root = Path(args.out), Path(args.root)
    os.makedirs(out, exist_ok=True)
    name_a, a = args.a.split("=", 1)
    name_b, b = args.b.split("=", 1)

    results = fixtures(root, a, b) if args.mode == "fixtures" else project(root, a, b, out)
    kept, inputs, unequal, no_report = {}, 0, 0, []
    only = {name_a: collections.Counter(), name_b: collections.Counter()}
    totals = {name_a: 0, name_b: 0}
    for label, da, sa, db, sb in results:
        inputs += 1
        if da is None or db is None or sa != sb:
            no_report.append("%s: %s %s, %s %s" % (label, name_a, sa, name_b, sb))
        if da is None or db is None:
            continue
        ca, cb = canonical(da), canonical(db)
        totals[name_a] += sum(ca.values())
        totals[name_b] += sum(cb.values())
        only_a, only_b = ca - cb, cb - ca
        if not only_a and not only_b:
            continue
        unequal += 1
        kept[label] = {name_a: sorted(only_a.elements()), name_b: sorted(only_b.elements())}
        print(label, flush=True)
        for name, diff in ((name_a, only_a), (name_b, only_b)):
            for text in sorted(diff.elements()):
                only[name][json.loads(text).get("ruleId")] += 1
                print("  only %s: %s" % (name, describe(text)), flush=True)

    json.dump(kept, open(out / ("%s.json" % args.mode), "w"), indent=1, sort_keys=True)
    print("\n%s: %d inputs, %d with a difference" % (args.mode, inputs, unequal))
    for name in (name_a, name_b):
        print("  %s: %d diagnostics, %d only there %s" % (
            name, totals[name], sum(only[name].values()), dict(sorted(only[name].items()))))
    print("  runs without a report, or that end differently: %d" % len(no_report))
    for line in no_report:
        print("    " + line)
    sys.stdout.flush()


if __name__ == "__main__":
    main()
