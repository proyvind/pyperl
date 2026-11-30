"""Locate the bundled Python::Object modules for the embedded Perl."""

from builtins import aiter, anext
from contextlib import contextmanager
from contextvars import ContextVar
from inspect import isawaitable
import os

perl_library = os.path.join(os.path.dirname(os.path.realpath(__file__)), "_pyperl")

_binary_strings = ContextVar("pyperl_binary_strings", default=False)


def _callback_ids(value):
    """Find callbacks held as data, excluding an instance's class implementation."""
    from gc import get_referents, is_tracked
    from types import BuiltinFunctionType, FunctionType, MethodType, ModuleType

    pending = [value]
    seen = set()
    callbacks = set()
    while pending:
        item = pending.pop()
        key = id(item)
        if key in seen:
            continue
        seen.add(key)
        if callable(item):
            callbacks.add(key)
        if isinstance(item, (FunctionType, BuiltinFunctionType, type, ModuleType)):
            continue
        if isinstance(item, MethodType):
            pending.append(item.__self__)
        elif is_tracked(item):
            pending.extend(child for child in get_referents(item) if child is not type(item))
    return callbacks


def _copy_into_perl_thread(value, memo):
    from copy import deepcopy

    entries = len(memo)
    try:
        copied = deepcopy(value, memo)
        callbacks = _callback_ids(value)
        if callbacks and not callbacks.isdisjoint(_callback_ids(copied)):
            raise TypeError("callback has no independent copy in the Perl ithread")
        return copied
    except BaseException:
        # deepcopy registers containers before visiting their children. Keep
        # earlier successful copies, and discard this attempt's partial ones.
        while len(memo) > entries:
            memo.popitem()
        raise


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
    """Run a Perl callback inside an async with block."""
    async with manager as resource:
        result = callback(resource)
        return await result if isawaitable(result) else result


async def async_for(iterable, callback):
    """Visit each item in order, awaiting asynchronous callbacks."""
    async for item in iterable:
        result = callback(item)
        if isawaitable(result):
            await result


def run_awaitable(awaitable):
    import asyncio

    message = "Return the awaitable to the running Python event loop"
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
