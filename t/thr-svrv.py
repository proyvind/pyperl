"""Perl references retain the original interpreter through deferred destruction."""
import gc
from tests.thread_helpers import start, tap

import perl

if not perl.MULTI_PERL:
    tap("1..0 # SKIP requires MULTI_PERL")
    raise SystemExit

tap("1..5")
destroyed = []


def create_reference(owner):
    configure = perl.eval("""
        sub Foo::hello { "Hello" }
        sub Foo::DESTROY { $main::notify->($main::owner) }
        sub { ($main::owner, $main::notify) = @_; bless [], "Foo" }
    """)
    return configure(owner, destroyed.append)


perl_obj = create_reference("parent")


def replace_reference():
    global perl_obj
    try:
        perl_obj.hello()
    except ValueError:
        pass
    else:
        raise AssertionError("accepted a reference from another interpreter")
    perl_obj = create_reference("worker")
    return perl_obj.hello()


assert start(replace_reference).result() == "Hello"
tap("ok 1")
# Free-threaded CPython can defer a cross-thread decref until collection.
gc.collect()
assert destroyed == ["parent"], destroyed
tap("ok 2")
try:
    perl_obj.hello()
except ValueError:
    tap("ok 3")
else:
    raise AssertionError("the parent used a worker's Perl reference")
perl_obj = None
gc.collect()
assert destroyed == ["parent", "worker"], destroyed
tap("ok 4")
assert perl.eval("$main::owner") == "parent"
tap("ok 5")
