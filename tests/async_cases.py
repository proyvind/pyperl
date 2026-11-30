import asyncio
import sys
from tests.compat import Case
import perl


def run_async(awaitable):
    if hasattr(asyncio, "run"):
        return asyncio.run(awaitable)
    loop = asyncio.new_event_loop()
    try:
        asyncio.set_event_loop(loop)
        return loop.run_until_complete(awaitable)
    finally:
        asyncio.set_event_loop(None)
        loop.close()


class AsyncProtocols(Case):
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

        run_async(run())

    def test_aiter_and_anext_from_perl(self):
        class Stream:
            def __aiter__(self):
                return self

            async def __anext__(self):
                raise StopAsyncIteration

        stream = Stream()
        begin = perl.eval("sub { Python::aiter($_[0]) }")
        advance = perl.eval("sub { Python::anext(@_) }")
        self.assertIs(begin(stream), stream)

        async def run():
            self.assertEqual(await advance(stream, 42), 42)
            with self.assertRaises(StopAsyncIteration):
                await advance(stream)

        run_async(run())
        with self.assertRaises(TypeError):
            begin(1)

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

        run_async(already_running())
        if sys.version_info >= (3, 11):
            group = ExceptionGroup("example", [ValueError("member")])

            def fail():
                raise group

            handles = perl.eval('sub { eval { $_[0]->() }; $@->matches("ExceptionGroup") }')
            self.assertTrue(handles(fail))
            with self.assertRaises(ExceptionGroup) as caught:
                perl.eval("sub { $_[0]->() }")(fail)
            self.assertIs(caught.exception, group)

    def test_await_pending_future_on_its_own_loop(self):
        loop = asyncio.new_event_loop()
        try:
            future = asyncio.Future(loop=loop)
            loop.call_soon(future.set_result, 42)
            wait = perl.eval("sub { Python::await($_[0]) }")
            self.assertEqual(wait(future), 42)
        finally:
            loop.close()

    def test_async_iteration_awaits_each_perl_callback(self):
        events = []

        class Stream:
            def __init__(self):
                self.items = iter(range(3))

            def __aiter__(self):
                return self

            async def __anext__(self):
                item = next(self.items, None)
                if item is None:
                    raise StopAsyncIteration
                events.append(("yield", item))
                return item

        async def visit(item):
            await asyncio.sleep(0)
            events.append(("visit", item))

        consume = perl.eval("""
            use Python qw(async_for);
            sub { my ($it, $visit) = @_; async_for($it, sub { $visit->($_[0]) }) }
        """)
        run_async(consume(Stream(), visit))
        self.assertEqual(events, [(step, n) for n in range(3) for step in ("yield", "visit")])
        seen = []
        perl.eval("sub { Python::await($_[0]) }")(consume(Stream(), seen.append))
        self.assertEqual(seen, [0, 1, 2])

    def test_async_context_handles_errors_and_cancellation(self):
        events = []

        class Manager:
            async def __aenter__(self):
                return 21

            async def __aexit__(self, error_type, error, traceback):
                suppress = isinstance(error, perl.PerlError)
                if suppress:
                    events.append(error.value.strip())
                events.append("exit")
                return suppress

        enter = perl.eval("sub { Python::with_async_context($_[0], $_[1]) }")
        double = perl.eval("sub { 2 * $_[0] }")
        fail = perl.eval(r'sub { die "perl callback\n" }')

        async def run():
            self.assertEqual(await enter(Manager(), double), 42)
            self.assertIsNone(await enter(Manager(), fail))
            started = asyncio.Event()

            async def wait(value):
                started.set()
                await asyncio.Future()

            task = asyncio.ensure_future(enter(Manager(), wait))
            await started.wait()
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task

        run_async(run())
        self.assertEqual(events, ["exit", "perl callback", "exit", "exit"])
