from contextlib import contextmanager
import sys
from tests.compat import Case
import perl

if sys.version_info >= (3, 5):
    from tests.async_cases import AsyncProtocols


class BridgeProtocols(Case):
    def test_eval_uses_perl_context_and_unicode_source(self):
        source = 'sub { defined wantarray ? (wantarray ? (2, 4) : "øy") : () }->()'
        self.assertEqual(perl.eval(source), "øy")
        self.assertEqual(perl.eval_tuple(source), (2, 4))
        self.assertEqual(perl.eval(source, __wantarray__=True), (2, 4))
        self.assertIsNone(perl.eval(source, __wantarray__=None))
        with self.assertRaises(TypeError):
            perl.eval(source, True)
        self.assertEqual(perl.eval(code=source, __wantarray__=True), (2, 4))
        self.assertEqual(perl.eval_tuple("()"), ())
        self.assertEqual(perl.eval_tuple("undef"), (None,))
        self.assertEqual(perl.eval('length("Ø🌍")'), 2)
        with self.assertRaisesRegex(perl.PerlError, "bad list"):
            perl.eval_tuple('die "bad list"')

    def test_await_on_historical_python(self):
        if sys.version_info >= (3, 5):
            self.skipTest("native coroutine tests cover this runtime")
        wait = perl.eval("sub { Python::await($_[0]) }")
        if sys.version_info < (3, 4):
            with self.assertRaises(NotImplementedError):
                wait(None)
            return
        import asyncio
        loop = asyncio.new_event_loop()
        try:
            asyncio.set_event_loop(loop)
            future = asyncio.Future(loop=loop)
            loop.call_soon(future.set_result, 42)
            self.assertEqual(wait(future), 42)
        finally:
            asyncio.set_event_loop(None)
            loop.close()

    def test_mapping_iteration_and_sequence_iteration(self):
        mapping = perl.eval('{ "a" => 1, "ø" => 2 }')
        keys = iter(mapping)
        mapping["new"] = 3
        self.assertEqual(set(keys), {"a", "ø"})
        self.assertEqual(dict(mapping), {"a": 1, "ø": 2, "new": 3})
        self.assertEqual(list(perl.array(range(3))), [0, 1, 2])
        with self.assertRaises(TypeError):
            iter(perl.get_ref("$"))

    def test_perl_native_booleans(self):
        if not perl.eval('$] >= 5.036'):
            self.skipTest("Perl 5.36 introduced native boolean introspection")
        echo = perl.eval("sub { $_[0] }")
        for flag in (True, False):
            self.assertIs(echo(flag), flag)
        self.assertIs(perl.eval("2 > 1"), True)
        self.assertIs(type(echo(1)), int)

    def test_positional_only_and_keyword_only_arguments(self):
        if sys.version_info >= (3, 8):
            namespace = {}
            exec("def scale(value, /, *, factor): return value * factor", namespace)
            scale = namespace["scale"]
        else:
            def scale(value, *, factor):
                return value * factor

        for body in ('$_[0]->(6, Python::KW(factor => 7))',
                     'Python::funcall($_[0], 6, *factor => 7)'):
            self.assertEqual(perl.eval("sub { " + body + " }")(scale), 42)
        with self.assertRaises(TypeError):
            perl.eval("sub { $_[0]->(6, 7) }")(scale)
        if sys.version_info >= (3, 8):
            with self.assertRaises(TypeError):
                perl.eval("sub { $_[0]->(Python::KW(value => 2, factor => 3)) }")(scale)

    def test_iterators_and_context_manager_cleanup(self):
        self.assertEqual(perl.eval("""
            my $it = Python::iter(Python::range(1, 4));
            join ',', map { Python::next($it, -1) } 1..4;
        """), "1,2,3,-1")
        events = []

        @contextmanager
        def manager():
            events.append("enter")
            try:
                yield 21
            finally:
                events.append("exit")

        self.assertEqual(perl.eval("sub { Python::with_context($_[0], sub { 2 * $_[0] }) }")
                         (manager()), 42)
        with self.assertRaisesRegex(perl.PerlError, "from Perl"):
            perl.eval('sub { Python::with_context($_[0], sub { die "from Perl" }) }')(manager())
        self.assertEqual(events, ["enter", "exit", "enter", "exit"])

    def test_python_slices_and_descriptor_errors(self):
        values = list(range(6))
        action = perl.eval("""
            sub {
                my ($values, $new) = @_;
                my $slice = Python::slice(1, 5, 2);
                my $old = Python::getitem($values, $slice);
                Python::setitem($values, $slice, $new);
                Python::delitem($values, Python::slice(0, 1));
                return $old;
            }
        """)
        self.assertEqual(action(values, [10, 30]), [1, 3])
        self.assertEqual(values, [10, 2, 30, 4, 5])

        class Problem:
            @property
            def prop(self):
                raise ValueError("descriptor failed")

            def __bool__(self):
                raise ValueError("truth failed")

        probe = perl.eval("sub { Python::hasattr($_[0], $_[1]) }")
        self.assertFalse(probe(Problem(), "missing"))
        with self.assertRaisesRegex(ValueError, "descriptor failed"):
            probe(Problem(), "prop")
        with self.assertRaisesRegex(ValueError, "truth failed"):
            perl.eval("sub { !!$_[0] }")(Problem())
        self.assertEqual(perl.eval("sub { Python::hash($_[0]) }")(type), hash(type))
