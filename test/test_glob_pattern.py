#!/usr/bin/env python3
"""Compare the patterns for names with fnmatch() of the C library.

Copyright (C) 2026 Qore Technologies, s.r.o.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform.startswith("linux") and os.confstr_names.get("CS_GNU_LIBC_VERSION")
                     and (os.confstr("CS_GNU_LIBC_VERSION") or "").startswith("glibc"), "compares with glibc")
class GlobPatternTest(unittest.TestCase):
    def test_same_as_fnmatch(self):
        with tempfile.TemporaryDirectory(prefix="glob-pattern-") as directory:
            probe = Path(directory) / "probe"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++11", "-Wall", "-Wextra", "-Werror", "-O2",
                            "-I" + str(ROOT / "src"), str(ROOT / "test/glob-probe.cpp"), "-o", str(probe)], check=True)
            result = subprocess.run([str(probe)], capture_output=True, timeout=100)
            self.assertEqual(0, result.returncode, result.stdout.decode(errors="replace"))
            self.assertIn(b" 0 different", result.stdout)


if __name__ == "__main__":
    unittest.main()
