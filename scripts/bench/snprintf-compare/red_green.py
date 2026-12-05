#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The checks that the fix adds or changes, run with one analyzer.

Usage: red_green.py ANALYZER fail|pass

The fixtures and run_test.py are those of /work/fix. With main's analyzer the checks of a buffer
that snprintf fills must fail, with the fix's they must pass. The fixtures of what must stay
reported must pass with both. Exits 0 when that holds.
"""
import importlib.util
import os
import sys
from pathlib import Path

FIX = Path(os.environ.get("FIX_ROOT", "/work/fix"))
UNINITIALIZED = FIX / "test" / "uninitialized-variable"
SECURITY = FIX / "test" / "security"

FILLED = [
    UNINITIALIZED / "uninitialized-local-snprintf-destination.c",
    UNINITIALIZED / "uninitialized-local-snprintf-variable-size.c",
    UNINITIALIZED / "uninitialized-local-vsnprintf-destination.c",
    UNINITIALIZED / "uninitialized-local-snprintf-first-byte.c",
    UNINITIALIZED / "uninitialized-local-snprintf-wrapper.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size-on-path.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size-local.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size-wrapper.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size-field.c",
    UNINITIALIZED / "uninitialized-local-snprintf-zero-size-computed.c",
    SECURITY / "format-string" / "02_format_string.c",
    SECURITY / "command-injection" / "08_command_injection.c",
]
STILL_REPORTED = [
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
    new["check_uninitialized_snprintf_cross_tu"] = run_test.check_uninitialized_snprintf_cross_tu()
    new["check_uninitialized_snprintf_sized_cross_tu"] = (
        run_test.check_uninitialized_snprintf_sized_cross_tu())
    new["check_uninitialized_snprintf_promoted_size"] = (
        run_test.check_uninitialized_snprintf_promoted_size())
    kept = {path.name: fixture(path) for path in STILL_REPORTED}

    print("with %s:" % analyzer)
    for name, ok in {**new, **kept}.items():
        print("  %-52s %s" % (name, "passes" if ok else "FAILS"))
    wanted = expected == "pass"
    as_expected = all(ok == wanted for ok in new.values()) and all(kept.values())
    print("as expected (the checks of a filled buffer %s, what stays reported passes): %s" % (
        expected, as_expected), flush=True)
    sys.exit(0 if as_expected else 1)


if __name__ == "__main__":
    main()
