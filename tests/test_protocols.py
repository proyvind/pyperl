import asyncio
from contextlib import asynccontextmanager, contextmanager
import sys
import unittest

import perl


class BridgeProtocols(unittest.TestCase):
    def test_eval_uses_perl_context_and_unicode_source(self):
        source = 'sub { defined wantarray ? (wantarray ? (2, 4) : "øy") : () }->()'
        self.assertEqual(perl.eval(source), "øy")
        self.assertEqual(perl.eval_tuple(source), (2, 4))
        self.assertEqual(perl.eval(source, __wantarray__=True), (2, 4))
        self.assertIsNone(perl.eval(source, __wantarray__=None))
        self.assertEqual(perl.eval_tuple("()"), ())
        self.assertEqual(perl.eval_tuple("undef"), (None,))
        self.assertEqual(perl.eval('length("Ø🌍")'), 2)
        with self.assertRaisesRegex(perl.PerlError, "bad list"):
            perl.eval_tuple('die "bad list"')

    def test_mapping_iteration_and_sequence_iteration(self):
        mapping = perl.eval('{ "a" => 1, "ø" => 2 }')
        keys = iter(mapping)
        mapping["new"] = 3
        self.assertEqual(set(keys), {"a", "ø"})
        self.assertEqual(dict(mapping), {"a": 1, "ø": 2, "new": 3})
        self.assertEqual(list(perl.array(range(3))), [0, 1, 2])
        with self.assertRaises(TypeError):
            iter(perl.get_ref("$"))

    def test_byte_strings_are_scoped_to_the_async_task(self):
        echo = perl.eval("sub { $_[0] }")

        async def binary():
            with perl.byte_strings():
                await asyncio.sleep(0)
                self.assertEqual(echo(b"ASCII\0"), b"ASCII\0")
                self.assertEqual(echo("blå"), "blå")
                with perl.byte_strings():
                    self.assertEqual(echo(b""), b"")
            self.assertEqual(echo(b"ASCII"), "ASCII")

        async def legacy():
            await asyncio.sleep(0)
            self.assertEqual(echo(b"ASCII"), "ASCII")

        async def run():
            await asyncio.gather(binary(), legacy())

        asyncio.run(run())

    def test_perl_native_booleans(self):
        if not perl.eval('$] >= 5.036'):
            self.skipTest("Perl 5.36 introduced native boolean introspection")
        echo = perl.eval("sub { $_[0] }")
        for flag in (True, False):
            self.assertIs(echo(flag), flag)
        self.assertIs(perl.eval("2 > 1"), True)
        self.assertIs(type(echo(1)), int)

    def test_positional_only_and_keyword_only_arguments(self):
        def scale(value, /, *, factor):
            return value * factor

        for body in ('$_[0]->(6, Python::KW(factor => 7))',
                     'Python::funcall($_[0], 6, *factor => 7)'):
            self.assertEqual(perl.eval("sub { " + body + " }")(scale), 42)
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

    def test_await_and_exception_identity(self):
        async def answer():
            await asyncio.sleep(0)
            return 42

        wait = perl.eval("sub { Python::await($_[0]) }")
        self.assertEqual(wait(answer()), 42)

        async def already_running():
            pending = answer()
            with self.assertRaisesRegex(RuntimeError, "running Python event loop"):
                wait(pending)
            self.assertEqual(await pending, 42)

        asyncio.run(already_running())
        if sys.version_info >= (3, 11):
            group = ExceptionGroup("example", [ValueError("member")])

            def fail():
                raise group

            handles = perl.eval('sub { eval { $_[0]->() }; $@->matches("ExceptionGroup") }')
            self.assertTrue(handles(fail))
            with self.assertRaises(ExceptionGroup) as caught:
                perl.eval("sub { $_[0]->() }")(fail)
            self.assertIs(caught.exception, group)

    def test_async_iteration_awaits_each_perl_callback(self):
        events = []

        async def stream():
            for item in range(3):
                events.append(("yield", item))
                yield item

        async def visit(item):
            await asyncio.sleep(0)
            events.append(("visit", item))

        consume = perl.eval("""
            use Python qw(async_for);
            sub { my ($it, $visit) = @_; async_for($it, sub { $visit->($_[0]) }) }
        """)
        asyncio.run(consume(stream(), visit))
        self.assertEqual(events, [(step, n) for n in range(3) for step in ("yield", "visit")])
        seen = []
        perl.eval("sub { Python::await($_[0]) }")(consume(stream(), seen.append))
        self.assertEqual(seen, [0, 1, 2])

    def test_async_context_handles_errors_and_cancellation(self):
        events = []

        @asynccontextmanager
        async def manager():
            try:
                yield 21
            except perl.PerlError as error:
                events.append(error.value.strip())
            finally:
                events.append("exit")

        enter = perl.eval("sub { Python::with_async_context($_[0], $_[1]) }")
        double = perl.eval("sub { 2 * $_[0] }")
        fail = perl.eval(r'sub { die "perl callback\n" }')

        async def run():
            self.assertEqual(await enter(manager(), double), 42)
            self.assertIsNone(await enter(manager(), fail))
            started = asyncio.Event()

            async def wait(value):
                started.set()
                await asyncio.Future()

            task = asyncio.create_task(enter(manager(), wait))
            await started.wait()
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task

        asyncio.run(run())
        self.assertEqual(events, ["exit", "perl callback", "exit", "exit"])
