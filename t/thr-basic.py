"""Two Python workers see shared or private Perl variables according to the build."""
from concurrent.futures import ThreadPoolExecutor
from threading import Event

import perl

print("1..1", flush=True)
first_write = Event()
second_write = Event()
perl.eval('$main::worker_value = "main"')


def first():
    perl.eval('$main::worker_value = "first"')
    first_write.set()
    assert second_write.wait(120)
    return perl.eval('$main::worker_value')


def second():
    assert first_write.wait(120)
    previous = perl.eval('$main::worker_value')
    perl.eval('$main::worker_value = "second"')
    second_write.set()
    return previous


with ThreadPoolExecutor(2) as pool:
    first_result = pool.submit(first)
    second_result = pool.submit(second)
    observed = first_result.result(), second_result.result(), perl.eval('$main::worker_value')

expected = ("first", None, "main") if perl.MULTI_PERL else ("second", "first", "second")
assert observed == expected, observed
print("ok 1")
