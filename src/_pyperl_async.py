"""Asynchronous protocol implementations for runtimes with native coroutines."""

def aiter(iterable):
    method = getattr(type(iterable), "__aiter__", None)
    if method is None:
        raise TypeError("object is not an async iterable")
    iterator = method(iterable)
    if not hasattr(type(iterator), "__anext__"):
        import sys
        from inspect import isawaitable
        if sys.version_info < (3, 7) and isawaitable(iterator):
            return iterator
        raise TypeError("__aiter__ returned an object without __anext__")
    return iterator


_missing = object()


def anext(iterator, default=_missing):
    method = getattr(type(iterator), "__anext__", None)
    if method is None:
        raise TypeError("object is not an async iterator")
    pending = method(iterator)
    if default is _missing:
        return pending

    async def with_default():
        try:
            return await pending
        except StopAsyncIteration:
            return default
    return with_default()


async def with_async_context(manager, callback):
    """Run a Perl callback in a Python async context and await its result if needed."""
    from inspect import isawaitable

    async with manager as resource:
        result = callback(resource)
        return await result if isawaitable(result) else result


async def async_for(iterable, callback):
    """Visit an async iterable in order with a synchronous or asynchronous callback."""
    from inspect import isawaitable

    import sys
    if sys.version_info < (3, 5, 2):
        # These two CPython releases awaited __aiter__ unconditionally.
        iterator = aiter(iterable)

        class LegacyAsyncIterable:
            async def __aiter__(self):
                return await iterator if isawaitable(iterator) else iterator

        iterable = LegacyAsyncIterable()
    async for item in iterable:
        result = callback(item)
        if isawaitable(result):
            await result


async def resolve(awaitable):
    return await awaitable
