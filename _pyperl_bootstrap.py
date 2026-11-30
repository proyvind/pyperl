"""Locate the bundled Python::Object modules for the embedded Perl."""

from contextlib import contextmanager
from contextvars import ContextVar
from pathlib import Path

perl_library = str(Path(__file__).resolve().with_name("_pyperl"))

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


async def with_async_context(manager, callback):
    """Run a Perl callback in a Python async context and await its result if needed."""
    from inspect import isawaitable

    async with manager as resource:
        result = callback(resource)
        return await result if isawaitable(result) else result


async def async_for(iterable, callback):
    """Visit an async iterable in order with a synchronous or asynchronous callback."""
    from inspect import isawaitable

    async for item in iterable:
        result = callback(item)
        if isawaitable(result):
            await result


def run_awaitable(awaitable):
    """Drive an awaitable when Perl owns the calling thread's event loop."""
    import asyncio

    try:
        asyncio.get_running_loop()
    except RuntimeError:
        pass
    else:
        raise RuntimeError("Return the awaitable to the running Python event loop")

    async def resolve():
        return await awaitable

    return asyncio.run(resolve())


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
    return open("<Perl filehandle>", modes[mode], buffering=0,
                opener=lambda name, flags: os.dup(fd))
