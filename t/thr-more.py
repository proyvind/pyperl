"""A shared interpreter's reference can be used by a different Python worker."""
from concurrent.futures import ThreadPoolExecutor

import perl

if perl.MULTI_PERL:
    print("1..0 # SKIP requires a shared Perl interpreter")
    raise SystemExit

print("1..1", flush=True)
inc = perl.get_ref("@INC")
first = inc[0]
with ThreadPoolExecutor(1) as pool:
    assert pool.submit(lambda: inc[0]).result(120) == first
print("ok 1")
