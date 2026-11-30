import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import perl
from _pyperl_bootstrap import perl_library


class PerlHostTests(unittest.TestCase):
    @unittest.skipUnless(perl.BOOT_FROM_PERL, "requires an embedding build")
    def test_perl_hosts_python(self):
        source = r"""
use strict;
use warnings;
use Python;
our $value = 21;
sub twice { return 2 * $_[0] }
my $error = eval { Python::eval("1/0") };
die "lost Python exception" unless ref($@) eq "Python::Err";
eval { Python::eval("1", "invalid globals") };
die "invalid globals accepted" unless $@;
Python::exec(q{
import atexit
from concurrent.futures import ThreadPoolExecutor
import math
import perl

assert perl.eval("$main::value") == 21
assert perl.call("main::twice", 21) == 42
with ThreadPoolExecutor(1) as pool:
    assert pool.submit(perl.eval, "6 * 7").result(30) == 42
atexit.register(lambda: print("shutdown", perl.call("main::twice", 3)))
print("python", math.factorial(4))
});
die "wrong result" unless Python::eval("40 + 2") == 42;
"""
        with tempfile.TemporaryDirectory() as directory:
            env = {**os.environ, "PERL_DESTRUCT_LEVEL": "2"}
            env.pop("PYTHONPATH", None)
            result = subprocess.run(
                [os.environ.get("PERL", "perl"), "-I" + perl_library, "-e", source],
                cwd=Path(directory), env=env, capture_output=True, text=True, timeout=120,
            )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("Exception ignored", result.stderr, result.stderr)
        self.assertEqual(result.stdout.splitlines(), ["python 24", "shutdown 6"])
