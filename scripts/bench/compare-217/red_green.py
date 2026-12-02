#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The checks that the fix adds, run with one analyzer.

Usage: red_green.py ANALYZER fail|pass

The fixtures and run_test.py are those of /work/fix. With main's analyzer the three new checks
must fail, with the fix's they must pass. The fixture of takes_void(), which the fix does not
change, and the fixture of a virtual function must pass with both. Exits 0 when that holds.
"""
import importlib.util
import os
import sys
from pathlib import Path

FIX = Path(os.environ.get("FIX_ROOT", "/work/fix"))
CONST = FIX / "test" / "pointer_reference-const_correctness"


def main():
    analyzer, expected = Path(sys.argv[1]), sys.argv[2]
    os.chdir(FIX)
    spec = importlib.util.spec_from_file_location("run_test", FIX / "run_test.py")
    run_test = importlib.util.module_from_spec(spec)
    sys.modules["run_test"] = run_test
    spec.loader.exec_module(run_test)
    run_test.RUN_CONFIG.analyzer = analyzer
    run_test.RUN_CONFIG.test_dir = FIX / "test"
    run_test.RUN_CONFIG.cache_enabled = False

    def fixture(name):
        ok, _, _, report = run_test.check_file(CONST / name)
        print(report, flush=True)
        return ok

    new = {
        "callback-signature.c": fixture("callback-signature.c"),
        "callback-lambda.cpp": fixture("callback-lambda.cpp"),
        "check_const_param_callback_cross_tu": run_test.check_const_param_callback_cross_tu(),
    }
    kept = {
        "advanced-cases.c (takes_void)": fixture("advanced-cases.c"),
        "callback-virtual-function.cpp": fixture("callback-virtual-function.cpp"),
    }

    print("with %s:" % analyzer)
    for name, ok in {**new, **kept}.items():
        print("  %-40s %s" % (name, "passes" if ok else "FAILS"))
    wanted = expected == "pass"
    as_expected = all(ok == wanted for ok in new.values()) and all(kept.values())
    print("as expected (the new checks %s, the kept one passes): %s" % (expected, as_expected),
          flush=True)
    sys.exit(0 if as_expected else 1)


if __name__ == "__main__":
    main()
