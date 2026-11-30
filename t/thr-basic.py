"""Two Python workers see shared or private Perl variables according to the build."""
from tests.thread_helpers import TEST_TIMEOUT, start, tap
from threading import Event

import perl

tap("1..1")
first_write = Event()
second_write = Event()
perl.eval('$main::worker_value = "main"')


def first():
    perl.eval('$main::worker_value = "first"')
    first_write.set()
    second_write.wait(TEST_TIMEOUT)
    assert second_write.is_set()
    return perl.eval('$main::worker_value')


def second():
    first_write.wait(TEST_TIMEOUT)
    assert first_write.is_set()
    previous = perl.eval('$main::worker_value')
    perl.eval('$main::worker_value = "second"')
    second_write.set()
    return previous


first_result = start(first)
second_result = start(second)
observed = first_result.result(), second_result.result(), perl.eval('$main::worker_value')

expected = ("first", None, "main") if perl.MULTI_PERL else ("second", "first", "second")
assert observed == expected, observed
print("ok 1")
