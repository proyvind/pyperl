# PyPerl (pyperl3)

This is a Python extension module that makes it possible to embed Perl
interpreter(s) in any Python program.  It can be used to invoke
arbitrary Perl code, load any Perl modules and make calls directly
into Perl functions.  The Perl code invoked can call back into Python
as it see fit.

Build and test
--------------

PyPerl supports CPython 3.10 through 3.15.2. Build against the headers
for the interpreter that will load the extension, with a C11 compiler
and a Perl 5 installation providing development headers and shared libperl.
Tested Perl versions include 5.26.3, 5.32.1, 5.40 and 5.44.
For Debian and Ubuntu, install build-essential, python3-dev, perl and
libperl-dev. Builds bundle Python::Object for the same Perl ABI used at
compile time. Rebuild after switching to an incompatible Perl ABI.

On native 64-bit Windows, use 64-bit CPython and Strawberry Perl with
its matching GCC on PATH. For a standard installation, add both
C:\Strawberry\perl\bin and C:\Strawberry\c\bin. To select another
installation, set PERL to its perl.exe and put its compiler on PATH.
When Strawberry Perl starts Python, put the directory containing the
matching python3XY.dll on PATH as well. For Cygwin, use Cygwin's own
Python, Perl and GCC together.

Install the distribution from PyPI and check the bridge:

    python -m pip install pyperl3
    python -c 'import perl; print(perl.eval("6 * 7"))'

To install from a source checkout:

    python -m pip install .

For local development, build the extension and run both suites:

    python setup.py build_ext --inplace
    PYTHONPATH=src python tests/run.py
    PYTHONPATH="$PWD/src:$PWD" PYTHONUNBUFFERED=1 prove --exec python t/*.py

On slow emulators, PYPERL_TEST_TIMEOUT controls how many seconds the tests
allow for worker threads and subprocesses. The default is 120.

Plain calls, callbacks, Perl references, context selection, Unicode and
the database adapters are available throughout the range. Python::await
drives asyncio futures and coroutines. Async iteration and async context
managers work throughout the supported range. The setting chosen with
perl.byte_strings() follows the current context across asynchronous tasks.

By default all Python threads share a single Perl interpreter. Use
PYPERL_MULTI_PERL=1 when building to give each thread its own interpreter.
The legacy MULTI_PERL marker file is also recognized. This mode requires
Perl built with ithreads. Perl references belong to their originating
interpreter and operations on them from another interpreter raise
ValueError. Run the test commands again after switching modes.

In a shared build, CPython subinterpreters see the same Perl globals,
loaded modules and Perl objects. Each Python interpreter owns its reference
type, exception class and byte-string setting. A Python callback retained
in Perl executes in the Python interpreter that created it. Once that
interpreter closes, calling the retained callback raises a Perl error.
MULTI_PERL builds use the main Python interpreter and give each Python
thread a private Perl interpreter.

On free-threaded CPython 3.13 and later, a shared build runs with the GIL
disabled. Calls into the process-wide Perl interpreter are serialized while
other Python threads can execute concurrently. MULTI_PERL builds use
CPython's compatibility GIL.

When Perl creates a thread with `threads->create`, Python objects in its
arguments and Perl variables are copied with Python's `copy.deepcopy`.
References to the same mutable object and cycles are preserved within a
copy. A value returned by `join` is copied back. Objects such as locks
that reject copying raise an error when used in the receiving thread.
Immutable values can retain their identity. A plain function or another
callback that the copy protocol would share makes the containing value
unavailable in the child. Callable instances with independent copies can
be used as callbacks. A Perl reference retained by a Python callback belongs to the
Perl thread that created it. Access after that thread exits raises
`ValueError`.

To start Python from Perl, build against a shared CPython library:

    PYPERL_BOOT_FROM_PERL=1 python -m pip install .
    pyperl_lib=$(python -c 'from _pyperl_bootstrap import perl_library; print(perl_library)')
    perl -I"$pyperl_lib" -MPython -e 'print Python::eval("6 * 7"), "\n"'

To make these modules discoverable on Perl's normal search path, run
`perl Makefile.PL && make install` in Python-Object. Set PYTHON to the
interpreter where you installed the wheel. Both installations use that
wheel's copy of the bridge.

The legacy BOOT_FROM_PERL marker enables the same build. Both directions
share one native module. From embedded Python, importing perl gives access
to the calling Perl interpreter. In MULTI_PERL mode, additional Python
threads receive their own Perl interpreters.

The Python API is documented in docs/perlmodule.pod. See
Python-Object/lib/Python/Object.pm and Python-Object/lib/Python.pm for the Perl
side of the bridge. The dbi and dbi2 adapters additionally require
Perl's DBI and a driver for the chosen database. With DBI and
DBD::SQLite installed, python tools/check_dbi.py runs the adapter integration
tests against an in-memory database. The unittest suite also runs these
tests when both Perl modules are available.
With DBD::SQLite, `dbi2` reports `None` for the optional `null_ok` field
in `cursor.description`. The driver can fail while looking up this field
for a result column computed by an expression.

## Building distributions

The Python modules are under `src/`, and their C and XS sources are under
`src/native/`. The Perl distribution uses `Python-Object/lib/`. The public
Python import names and the Perl module names are the same in a wheel
and a source installation.

With a current Python and the Perl development files installed, run:

    python -m pip install build twine
    python -m build
    python -m twine check --strict dist/*

The build produces a source archive and a native wheel built from that archive.
The source archive is the portable PyPI distribution. A local Linux wheel
links against the installed libperl. Its platform tag does not identify the
Perl ABI or the optional build modes. Distribute such wheels only to matching
runtimes. Build release artifacts from a clean checkout.

Installing the wheel also installs `perlsh`, an interactive Perl prompt
hosted by Python. It is also available through `python -m perlsh`.

The distribution includes the original license notice and both license texts.
