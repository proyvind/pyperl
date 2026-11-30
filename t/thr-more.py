"""A shared interpreter's reference can be used by a different Python worker."""
from tests.thread_helpers import start, tap

import perl

if perl.MULTI_PERL:
    print("1..0 # SKIP requires a shared Perl interpreter")
    raise SystemExit

tap("1..1")
inc = perl.get_ref("@INC")
first = inc[0]
assert start(lambda: inc[0]).result() == first
print("ok 1")
