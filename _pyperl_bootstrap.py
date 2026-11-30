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
