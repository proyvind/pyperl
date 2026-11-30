"""A Perl reference retains its owning interpreter when a worker exits."""
from tests.thread_helpers import start, tap

import perl

if not perl.MULTI_PERL:
    print("1..0 # SKIP requires MULTI_PERL")
    raise SystemExit

tap("1..5")
perl_obj = perl.eval("""
    sub Foo::hello { "Hello" }
    sub Foo::DESTROY { print "ok 2\\n" }
    bless {}, "Foo";
""")


def replace_reference():
    global perl_obj
    try:
        perl_obj.hello()
    except ValueError:
        tap("ok 1")
    else:
        raise AssertionError("accepted a reference from another interpreter")

    perl.eval('sub Foo::DESTROY { print "ok 4\\n" }')
    perl_obj = perl.get_ref("@")
    perl_obj.__class__ = "Foo"
    tap("ok 3")


start(replace_reference).result()
perl_obj = None
tap("ok 5")
