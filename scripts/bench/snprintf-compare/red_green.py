#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The checks around a checked result of snprintf, run with one analyzer.

Usage: red_green.py ANALYZER fail|pass

The fixtures and run_test.py are those of /work/fix. With the base's analyzer the check of the
reads after a checked result must fail, with the fix's it must pass. The fixtures of what must
stay reported, and those that the base already passes, must pass with both. Exits 0 when that
holds.
"""
import importlib.util
import os
import sys
from pathlib import Path

FIX = Path(os.environ.get("FIX_ROOT", "/work/fix"))
UNINITIALIZED = FIX / "test" / "uninitialized-variable"
SECURITY = FIX / "test" / "security"

FILLED = [
    UNINITIALIZED / "uninitialized-local-snprintf-checked-result.c",
]
STILL_REPORTED = [
    UNINITIALIZED / "uninitialized-local-snprintf-unchecked-result.c",
    UNINITIALIZED / "uninitialized-local-snprintf-format-bytes.c",
    UNINITIALIZED / "uninitialized-local-snprintf-failing-format.c",
    UNINITIALIZED / "uninitialized-local-snprintf-beyond-format.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size.c",
    UNINITIALIZED / "uninitialized-local-snprintf-unwritten-bytes.c",
    UNINITIALIZED / "uninitialized-local-snprintf-oversized-size.c",
]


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

    def fixture(path):
        ok, _, _, report = run_test.check_file(path)
        print(report, flush=True)
        return ok

    new = {path.name: fixture(path) for path in FILLED}
    kept = {path.name: fixture(path) for path in STILL_REPORTED}
    kept["check_uninitialized_snprintf_cross_tu"] = run_test.check_uninitialized_snprintf_cross_tu()

    print("with %s:" % analyzer)
    for name, ok in {**new, **kept}.items():
        print("  %-52s %s" % (name, "passes" if ok else "FAILS"))
    wanted = expected == "pass"
    as_expected = all(ok == wanted for ok in new.values()) and all(kept.values())
    print("as expected (the check of a checked result %s, what stays reported passes): %s" % (
        expected, as_expected), flush=True)
    sys.exit(0 if as_expected else 1)


if __name__ == "__main__":
    main()
