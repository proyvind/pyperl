"""Locate the bundled Python::Object modules for the embedded Perl."""

from contextlib import contextmanager
import os

perl_library = os.path.join(os.path.dirname(os.path.realpath(__file__)), "_pyperl")

try:
    from contextvars import ContextVar
except ImportError:
    from _thread import _local
    import sys
    from weakref import WeakKeyDictionary

    class _BinaryStrings(_local):
        value = False

        def __init__(self):
            self.tasks = WeakKeyDictionary()

        def current_task(self):
            asyncio = sys.modules.get("asyncio")
            if asyncio is not None and hasattr(asyncio, "Task"):
                try:
                    return asyncio.Task.current_task()
                except RuntimeError:
                    pass
            return None

        def get(self):
            task = self.current_task()
            return self.value if task is None else self.tasks.get(task, self.value)

        def set(self, value):
            task = self.current_task()
            previous = self.get()
            if task is None:
                self.value = value
            else:
                self.tasks[task] = value
            return previous

        reset = set

    _binary_strings = _BinaryStrings()
else:
    _binary_strings = ContextVar("pyperl_binary_strings", default=False)


@contextmanager
def byte_strings():
    """Read unflagged Perl strings as bytes within this Python context."""
    token = _binary_strings.set(True)
    try:
        yield
    finally:
        _binary_strings.reset(token)


def with_context(manager, callback):
    """Run a Perl callback inside a Python context manager."""
    with manager as resource:
        return callback(resource)


def _async_helper(name, *args):
    import sys
    if sys.version_info < (3, 5):
        raise NotImplementedError("native coroutine protocols require Python 3.5 or newer")
    import _pyperl_async
    return getattr(_pyperl_async, name)(*args)


try:
    from builtins import aiter, anext
except ImportError:
    def aiter(iterable):
        return _async_helper("aiter", iterable)

    def anext(iterator, *default):
        return _async_helper("anext", iterator, *default)


def with_async_context(manager, callback):
    return _async_helper("with_async_context", manager, callback)


def async_for(iterable, callback):
    return _async_helper("async_for", iterable, callback)


def run_awaitable(awaitable):
    import sys
    if sys.version_info < (3, 4):
        raise NotImplementedError("awaiting a future requires Python 3.4 or newer")
    import asyncio
    message = "Return the awaitable to the running Python event loop"
    if hasattr(asyncio, "get_running_loop"):
        try:
            asyncio.get_running_loop()
        except RuntimeError:
            pass
        else:
            raise RuntimeError(message)
        if isinstance(awaitable, asyncio.Future):
            owner = awaitable.get_loop()
            if owner.is_running():
                raise RuntimeError(message)
            return owner.run_until_complete(awaitable)
        return asyncio.run(_async_helper("resolve", awaitable))

    try:
        previous = asyncio.get_event_loop()
    except RuntimeError:
        previous = None
    if previous is not None and previous.is_running():
        raise RuntimeError(message)
    # Historical Future objects have no public get_loop() accessor.
    loop = awaitable._loop if isinstance(awaitable, asyncio.Future) else previous
    created = loop is None or (loop.is_closed() and loop is previous
                               and not isinstance(awaitable, asyncio.Future))
    if created:
        loop = asyncio.new_event_loop()
    if loop.is_running():
        raise RuntimeError(message)
    if loop is not previous:
        asyncio.set_event_loop(loop)
    try:
        pending = _async_helper("resolve", awaitable) if sys.version_info >= (3, 5) else awaitable
        return loop.run_until_complete(pending)
    finally:
        if loop is not previous:
            asyncio.set_event_loop(previous)
        if created:
            loop.close()


def dup_handle(file, mode="r"):
    """Duplicate a Python file descriptor as a raw Perl filehandle."""
    import operator
    import perl

    modes = {"r": "<&", "w": ">&", "r+": "+<&"}
    if mode not in modes:
        raise ValueError("mode must be 'r', 'w' or 'r+'")
    fd = operator.index(file.fileno() if hasattr(file, "fileno") else file)
    if fd < 0:
        raise ValueError("file descriptor must be non-negative")
    return perl.call("Python::_pyperl_dup_handle", fd, modes[mode])


def _open_descriptor(fd, mode):
    """Return a Python binary stream that owns its duplicate."""
    import os

    modes = {"r": "rb", "w": "wb", "r+": "r+b"}
    if mode not in modes:
        raise ValueError("mode must be 'r', 'w' or 'r+'")
    # The opener transfers ownership of the duplicate to FileIO, including
    # when initialization fails after opening the descriptor.
    import sys
    if sys.version_info >= (3, 3):
        return open("<Perl filehandle>", modes[mode], buffering=0,
                    opener=lambda name, flags: os.dup(fd))
    duplicate = os.dup(fd)
    try:
        return os.fdopen(duplicate, modes[mode], 0)
    except BaseException:
        os.close(duplicate)
        raise
