#!/usr/bin/env python3

import json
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
MULTI_PERL = os.environ.get("PYPERL_MULTI_PERL") == "1" or (ROOT / "MULTI_PERL").is_file()
BOOT_FROM_PERL = (
    os.environ.get("PYPERL_BOOT_FROM_PERL") == "1" or (ROOT / "BOOT_FROM_PERL").is_file()
)

compile_flags = shlex.split(
    subprocess.check_output([PERL, "-MExtUtils::Embed", "-e", "ccopts"], text=True)
)
link_flags = shlex.split(
    subprocess.check_output([PERL, "-MExtUtils::Embed", "-e", "ldopts"], text=True)
)
libperl, libpaths, dlext, archlib, ithreads, perl_cc, perl_version, perl_arch = subprocess.check_output(
    [PERL, "-MConfig", "-e", r'print join "\n", map { $Config{$_} // "undef" } '
     'qw(libperl libpth dlext archlib useithreads cc version archname)'],
    text=True,
).splitlines()

if MULTI_PERL and ithreads != "define":
    raise RuntimeError("MULTI_PERL requires Perl built with ithreads")

# Some distributions ship only a versioned shared library.
if sys.platform == "win32":
    link_flags = [str(Path(archlib, "CORE", libperl))]
elif sys.platform == "cygwin":
    # The import library already records Perl's transitive DLL dependencies.
    link_flags = [f"-L{archlib}/CORE", "-lperl"]
elif "-lperl" in link_flags:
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
    macros.extend([("BOOT_FROM_PERL", None),
                   ("PYPERL_EXECUTABLE", json.dumps(sys.executable))])

# Perl's loader and Python's extension loader must open the same binary.
native = Extension(
    "_pyperl.auto.Python.Object.Object",
    sources=sources,
    include_dirs=[str(XS)],
    define_macros=macros,
    extra_compile_args=compile_flags,
    extra_link_args=link_flags,
    depends=["bridge_state.h", "lang_lock.h", "lang_map.h", "perlmodule.h", "pyo.h",
             "svrv_object.h", "thrd_ctx.h", "try_perlapi.h",
             "Python-Object/PerlPyErr.h", "Python-Object/Object.xs", "Python-Object/typemap"],
)

if BOOT_FROM_PERL and sys.platform not in {"win32", "cygwin"}:
    library = sysconfig.get_config_var("LDLIBRARY")
    for directory in (sysconfig.get_config_var("LIBDIR"), Path(sys.base_prefix) / "lib"):
        if directory and library and (Path(directory) / library).is_file() and not library.endswith(".a"):
            native.extra_link_args.append(str(Path(directory) / library))
            native.runtime_library_dirs = [str(directory)]
            break
    else:
        raise RuntimeError("Embedding Python in Perl requires a shared libpython")


class BuildExt(build_ext):
    def finalize_options(self):
        super().finalize_options()
        if sys.platform == "win32" and self.compiler is None and "gcc" in perl_cc:
            self.compiler = "mingw32"

    def get_ext_filename(self, fullname):
        return os.path.join(*fullname.split(".")) + "." + dlext

    def get_export_symbols(self, ext):
        return ["PyInit_perl", "boot_Python__Object"]

    def run(self):
        mode = "multi" if MULTI_PERL else "shared"
        if BOOT_FROM_PERL:
            mode += "-embed-python"
        temporary = Path(self.build_temp)
        stamp = temporary / "pyperl-mode"
        configuration = json.dumps({
            "mode": mode, "perl": [perl_version, perl_arch, archlib, libperl, dlext, perl_cc],
            "compile": compile_flags, "link": link_flags,
            "host_python": sys.executable if BOOT_FROM_PERL else None,
        }, sort_keys=True)
        if not stamp.is_file() or stamp.read_text() != configuration:
            self.force = True
        self.build_temp = str(temporary / mode)
        work = Path(self.build_temp).resolve()
        work.mkdir(parents=True, exist_ok=True)
        xsinit = work / "perlxsi.c"
        if self.force or not xsinit.exists():
            subprocess.run([PERL, "-MExtUtils::Embed", "-e", "xsinit",
                            "--", "-o", str(xsinit)], check=True)
        object_c = work / "Object.c"
        subprocess.run([
            PERL, "-MExtUtils::ParseXS", "-e",
            "ExtUtils::ParseXS::process_file(filename => $ARGV[0], output => $ARGV[1],"
            " typemap => [$ARGV[2]], prototypes => 0)",
            str(XS / "Object.xs"), str(object_c), str(XS / "typemap"),
        ], check=True)
        self.extensions[0].sources = [*sources, str(xsinit), str(object_c)]
        destination = Path(self.build_lib) / "_pyperl"
        destinations = [destination, ROOT / "_pyperl"] if self.inplace else [destination]
        for bundle in destinations:
            # Older in-place builds left an extension that shadows perl.py.
            for name in ("perl", "perl2"):
                (bundle.parent / (name + sysconfig.get_config_var("EXT_SUFFIX"))).unlink(
                    missing_ok=True
                )
            (bundle / "auto" / "Python" / "Object").mkdir(parents=True, exist_ok=True)
            shutil.copytree(XS / "lib", bundle, dirs_exist_ok=True)
            shutil.copy2(XS / "Object.pm", bundle / "Python")
        super().run()
        stamp.write_text(configuration)

    def get_outputs(self):
        bundled = (Path(self.build_lib) / "_pyperl").rglob("*.pm")
        return super().get_outputs() + [str(path) for path in bundled]


setup(
    name="pyperl",
    version="1.0.1",
    description="Embed a Perl interpreter in Python",
    url="https://github.com/proyvind/pyperl",
    author="ActiveState",
    python_requires=">=3.10",
    py_modules=["perl", "_pyperl_bootstrap", "dbi", "dbi2", "perlpickle", "perlmod"],
    ext_modules=[native],
    cmdclass={"build_ext": BuildExt},
)
