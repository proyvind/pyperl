import os
import shlex
import subprocess
from tests.thread_helpers import start, temporary_directory
import sys
import unittest
from tests.compat import Case, skip_if

import perl

try:
    import _interpreters as interpreters
except ImportError:
    try:
        import _xxsubinterpreters as interpreters
    except ImportError:
        interpreters = None


def run(interpreter, code):
    source = "import sys\nsys.path[:0] = " + repr(sys.path) + "\n" + code
    failure = interpreters.run_string(interpreter, source)
    if failure:
        raise AssertionError(getattr(failure, "formatted", str(failure)))


class SubinterpreterTests(Case):
    def test_shared_perl_and_local_python_ownership(self):
        if interpreters is None:
            if perl.MULTI_PERL:
                self.skipTest("the legacy C embedding check uses shared Perl")
            if sys.version_info >= (3, 2):
                import _testcapi
                perl.eval("$main::subtest_n = 21")
                code = "import sys; sys.path[:0] = %r\nimport perl; assert perl.eval('$main::subtest_n *= 2') == 42" % sys.path
                self.assertEqual(_testcapi.run_in_subinterp(code), 0)
                self.assertEqual(perl.eval("$main::subtest_n"), 42)
            else:
                from distutils import sysconfig
                with temporary_directory() as directory:
                    binary = os.path.join(directory, "embed")
                    source = os.path.join(os.path.dirname(__file__), "subinterp_embed.c")
                    libdir = sysconfig.get_config_var("LIBDIR")
                    library = os.path.join(libdir, sysconfig.get_config_var("LDLIBRARY"))
                    cc = shlex.split(os.environ.get("CC") or sysconfig.get_config_var("CC"))
                    subprocess.check_call(cc + ["-I" + sysconfig.get_python_inc(), source, library,
                                                "-Wl,-rpath," + libdir, "-o", binary])
                    subprocess.check_call([binary], env=dict(os.environ, PYTHONPATH=os.pathsep.join(os.path.abspath(path or os.curdir) for path in sys.path)))
            return
        child = interpreters.create()
        try:
            if perl.MULTI_PERL:
                run(child, """
try:
    import perl
except ImportError:
    pass
else:
    raise AssertionError("a per-thread build accepted an isolated interpreter")
""")
                return
            perl.eval("$main::subtest_n = 21")
            perl.eval('sub { $main::parent_callback = $_[0]; return }')(lambda value: 2 * value)
            run(child, """
import perl
try:
    import _interpreters as ids
except ImportError:
    import _xxsubinterpreters as ids

def child_callback(value):
    here = ids.get_current()
    if isinstance(here, tuple):
        here = here[0]
    assert int(here) == CHILD_ID
    return perl.eval("sub { $main::parent_callback->($_[0]) }")(value) + 1

assert id(perl.PerlError) != PARENT_ERROR
assert id(type(perl.get_ref("$"))) != PARENT_REFERENCE
assert perl.eval("$main::subtest_n *= 2") == 42
perl.require("File::Spec")
perl.eval("sub { $main::child_callback = $_[0]; return }")(child_callback)
with perl.byte_strings():
    assert perl.eval('q(raw)') == b'raw'
""".replace("CHILD_ID", str(int(child))).replace("PARENT_ERROR", str(id(perl.PerlError)))
               .replace("PARENT_REFERENCE", str(id(type(perl.get_ref("$"))))))
            self.assertEqual(perl.eval("$main::subtest_n"), 42)
            self.assertTrue(perl.eval("exists $INC{'File/Spec.pm'}"))
            self.assertEqual(perl.eval("q(raw)"), "raw")
            self.assertEqual(perl.eval("$main::child_callback->(20)"), 41)
        finally:
            interpreters.destroy(child)
        with self.assertRaisesRegex(perl.PerlError, "originating Python interpreter has closed"):
            perl.eval("$main::child_callback->(20)")
        perl.eval("undef $main::child_callback; undef $main::parent_callback")

    @skip_if(perl.MULTI_PERL or interpreters is None, "requires user-managed Python subinterpreters and shared Perl")
    def test_two_isolated_interpreters_update_one_perl_global(self):
        children = [interpreters.create(), interpreters.create()]
        try:
            perl.eval("$main::subtest_total = 0")
            workers = [start(run, child, 'import perl\nfor _ in range(100): perl.eval("++$main::subtest_total")')
                       for child in children]
            for worker in workers:
                worker.result()
            self.assertEqual(perl.eval("$main::subtest_total"), 200)
        finally:
            for child in children:
                interpreters.destroy(child)
