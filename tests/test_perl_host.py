import os
import subprocess
from tests.thread_helpers import TEST_TIMEOUT, temporary_directory
import threading
import unittest

import perl
from _pyperl_bootstrap import perl_library


class PerlHostTests(unittest.TestCase):
    @unittest.skipIf(not perl.BOOT_FROM_PERL, "requires an embedding build")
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
import os
import threading
import math
import perl

assert perl.eval("$main::value") == 21
assert perl.call("main::twice", 21) == 42
out = []
worker = threading.Thread(target=lambda: out.append(perl.eval("6 * 7")))
worker.start()
worker.join(int(os.environ["PYPERL_TEST_TIMEOUT"]))
assert out == [42]
atexit.register(lambda: print("shutdown", perl.call("main::twice", 3)))
print("python", math.factorial(4))
});
use Config;
if ($Config{useithreads} && eval { require threads; 1 }) {
    my $parent = Python::list(11);
    my $worker = threads->create(sub { my $copy = shift; $copy->append(23); return $copy }, $parent);
    my $returned = $worker->join;
    die "lost child copy" unless Python::len($returned) == 2 && $returned->[1] == 23;
    die "modified parent" unless Python::len($parent) == 1;
}
die "wrong result" unless Python::eval("40 + 2") == 42;
"""
        with temporary_directory() as directory:
            env = dict(os.environ, PERL_DESTRUCT_LEVEL="2", PYPERL_TEST_TIMEOUT=str(TEST_TIMEOUT))
            env.pop("PYTHONPATH", None)
            process = subprocess.Popen(
                [os.environ.get("PERL", "perl"), "-I" + perl_library, "-e", source],
                cwd=directory, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                universal_newlines=True,
            )
            timer = threading.Timer(TEST_TIMEOUT, process.kill)
            timer.start()
            try:
                stdout, stderr = process.communicate()
            finally:
                timer.cancel()
                timer.join()
        self.assertEqual(process.returncode, 0, stderr)
        self.assertNotIn("Exception ignored", stderr, stderr)
        self.assertEqual(stdout.splitlines(), ["python 24", "shutdown 6"])
