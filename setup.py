#!/usr/bin/env python3
"""Build one extension loadable by both CPython and Perl."""

import json
import os
from os.path import abspath, dirname, isdir, isfile, join
import shlex
import shutil
import subprocess
import sys
try:
    import sysconfig
except ImportError:
    from distutils import sysconfig

try:
    from setuptools import Extension, setup
    from setuptools.command.build_ext import build_ext
    metadata = {"python_requires": ">=3.0"}
except ImportError:
    from distutils.core import Extension, setup
    from distutils.command.build_ext import build_ext
    metadata = {}


ROOT = dirname(abspath(__file__))
XS = join(ROOT, "Python-Object")
PERL = os.environ.get("PERL", "perl")
MULTI_PERL = os.environ.get("PYPERL_MULTI_PERL") == "1" or isfile(join(ROOT, "MULTI_PERL"))
BOOT_FROM_PERL = os.environ.get("PYPERL_BOOT_FROM_PERL") == "1" or isfile(join(ROOT, "BOOT_FROM_PERL"))


def perl_output(*arguments):
    process = subprocess.Popen([PERL] + list(arguments), stdout=subprocess.PIPE)
    output = process.communicate()[0]
    if process.returncode:
        raise subprocess.CalledProcessError(process.returncode, process.args if hasattr(process, "args") else PERL)
    return output.decode(sys.getfilesystemencoding() or "utf-8")


compile_flags = shlex.split(perl_output("-MExtUtils::Embed", "-e", "ccopts"))
link_flags = shlex.split(perl_output("-MExtUtils::Embed", "-e", "ldopts"))
libperl, libpaths, dlext, archlib, ithreads, perl_cc, perl_version, perl_arch = perl_output(
    "-MConfig", "-e", r'print join "\n", map { $Config{$_} // "undef" } '
    'qw(libperl libpth dlext archlib useithreads cc version archname)'
).splitlines()

if MULTI_PERL and ithreads != "define":
    raise RuntimeError("MULTI_PERL requires Perl built with ithreads")

if sys.platform == "win32":
    link_flags = [join(archlib, "CORE", libperl)]
elif sys.platform == "cygwin":
    link_flags = ["-L" + join(archlib, "CORE"), "-lperl"]
elif "-lperl" in link_flags:
    candidates = [flag[2:] for flag in link_flags if flag.startswith("-L")] + shlex.split(libpaths)
    if not any(isfile(join(path, "libperl.so")) for path in candidates):
        for path in candidates:
            if isfile(join(path, libperl)):
                link_flags[link_flags.index("-lperl")] = join(path, libperl)
                break

macros = []
if sys.platform == "win32" and sysconfig.get_config_var("Py_GIL_DISABLED"):
    macros.append(("Py_GIL_DISABLED", "1"))
sources = ["perlmodule.c", "lang_lock.c", "lang_map.c", "svrv_object.c", "pyo.c", "try_perlapi.c"]
if MULTI_PERL:
    macros.append(("MULTI_PERL", None))
    sources.append("thrd_ctx.c")
if BOOT_FROM_PERL:
    macros.extend([("BOOT_FROM_PERL", None), ("PYPERL_EXECUTABLE", json.dumps(sys.executable))])

native = Extension(
    "_pyperl.auto.Python.Object.Object", sources=sources,
    include_dirs=[XS], define_macros=macros,
    extra_compile_args=compile_flags, extra_link_args=link_flags,
    depends=["pycompat.h", "bridge_state.h", "lang_lock.h", "lang_map.h", "perlmodule.h",
             "pyo.h", "svrv_object.h", "thrd_ctx.h", "try_perlapi.h",
             "Python-Object/PerlPyErr.h", "Python-Object/Object.xs", "Python-Object/typemap"],
)

if BOOT_FROM_PERL and sys.platform not in ("win32", "cygwin"):
    library = sysconfig.get_config_var("LDLIBRARY")
    base_lib = join(getattr(sys, "base_prefix", sys.prefix), "lib")
    for directory in (sysconfig.get_config_var("LIBDIR"), base_lib):
        if directory and library and isfile(join(directory, library)) and not library.endswith(".a"):
            native.extra_link_args.append(join(directory, library))
            native.runtime_library_dirs = [directory]
            break
    else:
        raise RuntimeError("Embedding Python in Perl requires a shared libpython")


class BuildExt(build_ext):
    def finalize_options(self):
        super().finalize_options()
        if sys.platform == "win32" and self.compiler is None and "gcc" in perl_cc:
            self.compiler = "mingw32"

    def get_ext_filename(self, fullname):
        return join(*fullname.split(".")) + "." + dlext

    def get_export_symbols(self, ext):
        return ["PyInit_perl", "boot_Python__Object"]

    def run(self):
        mode = "multi" if MULTI_PERL else "shared"
        if BOOT_FROM_PERL:
            mode += "-embed-python"
        stamp = join(self.build_temp, "pyperl-mode")
        configuration = json.dumps({
            "mode": mode, "perl": [perl_version, perl_arch, archlib, libperl, dlext, perl_cc],
            "compile": compile_flags, "link": link_flags,
            "host_python": sys.executable if BOOT_FROM_PERL else None,
        }, sort_keys=True)
        previous = None
        if isfile(stamp):
            with open(stamp) as stream:
                previous = stream.read()
        if previous != configuration:
            self.force = True
        self.build_temp = join(self.build_temp, mode)
        work = abspath(self.build_temp)
        self.mkpath(work)
        xsinit = join(work, "perlxsi.c")
        if self.force or not isfile(xsinit):
            subprocess.check_call([PERL, "-MExtUtils::Embed", "-e", "xsinit", "--", "-o", xsinit])
        object_c = join(work, "Object.c")
        subprocess.check_call([
            PERL, "-MExtUtils::ParseXS", "-e",
            "ExtUtils::ParseXS::process_file(filename => $ARGV[0], output => $ARGV[1],"
            " typemap => [$ARGV[2]], prototypes => 0)",
            join(XS, "Object.xs"), object_c, join(XS, "typemap"),
        ])
        self.extensions[0].sources = sources + [xsinit, object_c]
        destinations = [join(self.build_lib, "_pyperl")]
        if self.inplace:
            destinations.append(join(ROOT, "_pyperl"))
        extension_suffix = sysconfig.get_config_var("EXT_SUFFIX") or sysconfig.get_config_var("SO") or ".so"
        for bundle in destinations:
            for name in ("perl", "perl2"):
                stale = join(dirname(bundle), name + extension_suffix)
                if isfile(stale):
                    os.unlink(stale)
            self.mkpath(join(bundle, "auto", "Python", "Object"))
            self.mkpath(join(bundle, "Python"))
            for directory, _, filenames in os.walk(join(XS, "lib")):
                target = join(bundle, os.path.relpath(directory, join(XS, "lib")))
                self.mkpath(target)
                for filename in filenames:
                    shutil.copy2(join(directory, filename), join(target, filename))
            shutil.copy2(join(XS, "Object.pm"), join(bundle, "Python"))
        super().run()
        with open(stamp, "w") as stream:
            stream.write(configuration)

    def get_outputs(self):
        outputs = super().get_outputs()
        for directory, _, filenames in os.walk(join(self.build_lib, "_pyperl")):
            outputs.extend(join(directory, name) for name in filenames if name.endswith(".pm"))
        return outputs


modules = ["perl", "_pyperl_bootstrap", "dbi", "dbi2", "perlpickle", "perlmod"]
if sys.version_info >= (3, 5):
    modules.append("_pyperl_async")

setup(
    name="pyperl", version="1.0.1",
    description="Embed a Perl interpreter in Python",
    url="https://github.com/proyvind/pyperl", author="ActiveState",
    py_modules=modules, ext_modules=[native], cmdclass={"build_ext": BuildExt}, **metadata
)
