from tests.thread_helpers import tap
tap("1..2")
import perl

perl.eval("""

Python::exec("
from tests.thread_helpers import tap
tap('ok 1')
n = 4
");

print "ok ", Python::eval("n//2"), "\n";

""")

