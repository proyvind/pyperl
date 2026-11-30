"""A Perl reference retains its owning interpreter when a worker exits."""
from concurrent.futures import ThreadPoolExecutor

import perl

if not perl.MULTI_PERL:
    print("1..0 # SKIP requires MULTI_PERL")
    raise SystemExit

print("1..5", flush=True)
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
        print("ok 1", flush=True)
    else:
        raise AssertionError("accepted a reference from another interpreter")

    perl.eval('sub Foo::DESTROY { print "ok 4\\n" }')
    perl_obj = perl.get_ref("@")
    perl_obj.__class__ = "Foo"
    print("ok 3", flush=True)


with ThreadPoolExecutor(1) as pool:
    pool.submit(replace_reference).result()
perl_obj = None
print("ok 5", flush=True)
