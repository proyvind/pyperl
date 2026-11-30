from tests.thread_helpers import start
import sys
import unittest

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


class SubinterpreterTests(unittest.TestCase):
    def test_shared_perl_and_local_python_ownership(self):
        if interpreters is None:
            if perl.MULTI_PERL:
                self.skipTest("this runtime has no Python subinterpreter module")
            try:
                from _testcapi import run_in_subinterp
            except ImportError:
                self.skipTest("CPython was built without its subinterpreter test APIs")
            perl.eval("$main::subtest_n = 21")
            code = "import sys; sys.path[:0] = %r\nimport perl; assert perl.eval('$main::subtest_n *= 2') == 42" % sys.path
            self.assertEqual(run_in_subinterp(code), 0)
            self.assertEqual(perl.eval("$main::subtest_n"), 42)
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

    @unittest.skipIf(interpreters is None or perl.MULTI_PERL, "requires shared Perl and subinterpreters")
    def test_perl_child_outlives_originating_python_interpreter(self):
        if not perl.eval("eval { require threads; require Thread::Queue; 1 }"):
            self.skipTest("Perl ithreads and Thread::Queue are required")
        perl.eval("$main::pyperl_gate = Thread::Queue->new")
        child = interpreters.create()
        try:
            run(child, """
import perl
perl.eval('''sub {
    $main::pyperl_reader = threads->create(sub {
        my $copy = shift;
        $main::pyperl_gate->dequeue;
        eval { Python::len($copy) };
        return "$@";
    }, $_[0]);
    return 1;
}''')([17])
""")
        finally:
            interpreters.destroy(child)
        reason = perl.eval("$main::pyperl_gate->enqueue(1); $main::pyperl_reader->join")
        self.assertIn("originating Python interpreter has closed", reason)
        perl.eval("undef $main::pyperl_reader; undef $main::pyperl_gate")

    @unittest.skipIf(perl.MULTI_PERL or interpreters is None, "requires user-managed Python subinterpreters and shared Perl")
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
