#!/usr/bin/env python3

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import sysconfig

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext


ROOT = Path(__file__).resolve().parent
XS = ROOT / "Python-Object"
PERL = os.environ.get("PERL", "perl")
MAKE = os.environ.get("MAKE", "make")
MULTI_PERL = (ROOT / "MULTI_PERL").is_file()
BOOT_FROM_PERL = (ROOT / "BOOT_FROM_PERL").is_file()

compile_flags = shlex.split(
    subprocess.check_output([PERL, "-MExtUtils::Embed", "-e", "ccopts"], text=True)
)
link_flags = shlex.split(
    subprocess.check_output([PERL, "-MExtUtils::Embed", "-e", "ldopts"], text=True)
)
libperl, libpaths, dlsrc = subprocess.check_output(
    [PERL, "-MConfig", "-e", 'print join "\n", @Config{qw(libperl libpth dlsrc)}'],
    text=True,
).splitlines()

# Some distributions ship only a versioned shared library.
if "-lperl" in link_flags:
    candidates = [
        Path(flag[2:]) for flag in link_flags if flag.startswith("-L")
    ] + [Path(path) for path in shlex.split(libpaths)]
    if not any((directory / "libperl.so").is_file() for directory in candidates):
        for directory in candidates:
            if (directory / libperl).is_file():
                link_flags[link_flags.index("-lperl")] = str(directory / libperl)
                break

macros = []
sources = ["perlmodule.c", "lang_lock.c", "lang_map.c", "svrv_object.c",
           "pyo.c", "try_perlapi.c"]
if MULTI_PERL:
    macros.append(("MULTI_PERL", None))
    sources.append("thrd_ctx.c")
if BOOT_FROM_PERL:
    macros.append(("BOOT_FROM_PERL", None))
else:
    sources.append("perlxsi.c")

use_dlopen = not BOOT_FROM_PERL and dlsrc == "dl_dlopen.xs"
extensions = [
    Extension(
        "perl2" if use_dlopen else "perl",
        sources=sources,
        define_macros=macros + ([("DL_HACK", None)] if use_dlopen else []),
        extra_compile_args=compile_flags,
        extra_link_args=[] if BOOT_FROM_PERL else link_flags,
        depends=["lang_lock.h", "lang_map.h", "perlmodule.h", "pyo.h",
                 "pycompat.h", "svrv_object.h", "thrd_ctx.h", "try_perlapi.h",
                 "Python-Object/PerlPyErr.h"],
    )
]
if use_dlopen:
    extensions.append(Extension(
        "perl", sources=["dlhack.c"], libraries=["dl"],
        define_macros=[("EXT_SUFFIX", f'"{sysconfig.get_config_var("EXT_SUFFIX")}"')],
    ))


class BuildExt(build_ext):
    def run(self):
        if not BOOT_FROM_PERL:
            subprocess.run([PERL, "-MExtUtils::Embed", "-e", "xsinit"],
                           cwd=ROOT, check=True)
        environment = {**os.environ, "PYTHON": sys.executable}
        subprocess.run([PERL, "Makefile.PL"], cwd=XS, env=environment, check=True)
        subprocess.run([MAKE], cwd=XS, env=environment, check=True)
        super().run()
        destination = Path(self.build_lib) / "_pyperl"
        if destination.exists():
            shutil.rmtree(destination)
        for kind in ("lib", "arch"):
            shutil.copytree(XS / "blib" / kind, destination, dirs_exist_ok=True)
        if self.inplace:
            local = ROOT / "_pyperl"
            if local.exists():
                shutil.rmtree(local)
            shutil.copytree(destination, local)
            shutil.copy2(ROOT / "_pyperl_bootstrap.py", Path(self.build_lib))

    def get_outputs(self):
        bundled = (Path(self.build_lib) / "_pyperl").rglob("*")
        return super().get_outputs() + [str(path) for path in bundled if path.is_file()]


setup(
    name="pyperl",
    version="1.0.1",
    description="Embed a Perl interpreter in Python",
    url="https://github.com/proyvind/pyperl",
    author="ActiveState",
    py_modules=["_pyperl_bootstrap", "dbi", "dbi2", "perlpickle", "perlmod"],
    ext_modules=extensions,
    cmdclass={"build_ext": BuildExt},
)
