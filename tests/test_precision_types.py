#!/usr/bin/env python3
"""Exercise the precision lint against a small Git checkout."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


RUNNER = Path(__file__).resolve().parents[1] / "scripts" / "check_precision_types.py"


class PrecisionTypesTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        subprocess.run(["git", "init", "-q", self.root], check=True)

    def write(self, name, contents, *, tracked=True):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents, encoding="utf-8")
        if tracked:
            subprocess.run(["git", "add", "--", name], cwd=self.root, check=True)

    def check_types(self):
        return subprocess.run(
            [sys.executable, RUNNER, "--root", self.root],
            capture_output=True, text=True,
        )

    def test_reports_keywords_in_macros_inactive_code_and_headers(self):
        self.write("Opcodes/example.c", r'''#define REAL double
#if 0
float suspended;
#endif
floa\
t spliced;
''')
        self.write("include/example.hpp", "using Slot = Container<double>;\n")
        self.write("include/csound_types.h", "typedef double cs_float64;\ndouble value;\n")

        result = self.check_types()
        self.assertEqual(result.returncode, 1, result.stderr)
        for location, name in [
            ("Opcodes/example.c:1:14", "double"),
            ("Opcodes/example.c:3:1", "float"),
            ("Opcodes/example.c:5:1", "float"),
            ("include/example.hpp:1:24", "double"),
            ("include/csound_types.h:2:1", "double"),
        ]:
            self.assertIn(f"{location}: error: raw '{name}' type", result.stdout)
        self.assertIn("Found 5 raw precision types in 3 of 3 files.", result.stdout)

    def test_ignores_comments_literals_and_header_names(self):
        self.write("Opcodes/example.cpp", r'''#include <float.h>
# include /* system header */ \
  <sdk/double.h>
#if __has_include(<sdk/float.hpp>)
#endif
// float, double \
double inside the continued comment
/* float */ cs_double sample;
const char *name = "double \"float\"";
const char *raw = u8R"tag(float
double)tag";
char letter = 'f';
cs_float floaty = 1.0f;
''')
        self.write("include/csound_types.h", """typedef float cs_float32;
typedef double cs_float64;
typedef cs_float64 cs_float;
typedef cs_float32 cs_double;
""")
        self.write("third_party/foreign.c", "float input;\n")
        self.write("InOut/libmpadec/foreign.h", "double output;\n")
        self.write("Opcodes/untracked.c", "double untracked;\n", tracked=False)

        result = self.check_types()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Precision type check passed for 2 files.", result.stdout)


if __name__ == "__main__":
    unittest.main()
