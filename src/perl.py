"""Load the binary shared by the Python and Perl extension loaders."""

import os
import sys

from _pyperl_bootstrap import perl_library


def _native_module(path):
    if sys.version_info < (3, 5):
        import imp
        return imp.load_dynamic(__name__, path)
    from importlib.machinery import ExtensionFileLoader, ModuleSpec

    loader = ExtensionFileLoader(__name__, path)
    spec = ModuleSpec(__name__, loader, origin=path)
    spec.has_location = True
    module = loader.create_module(spec)
    module.__spec__ = spec
    module.__loader__ = loader
    module.__file__ = path
    module.__package__ = ""
    return module


def _load_bridge():
    cached = vars(sys).get("_pyperl.native_module")
    if cached is not None:
        return cached
    directory = os.path.join(perl_library, "auto", "Python", "Object")
    for suffix in (".so", ".xs.dll", ".dll", ".bundle"):
        path = os.path.join(directory, "Object" + suffix)
        if os.path.isfile(path):
            break
    else:
        raise ImportError("Cannot find the PyPerl extension in " + directory)

    dll_directory = None
    if os.name == "nt" and hasattr(os, "add_dll_directory"):
        import shutil
        executable = shutil.which(os.environ.get("PERL", "perl"))
        if executable:
            dll_directory = os.add_dll_directory(os.path.dirname(os.path.realpath(executable)))
    try:
        if hasattr(sys, "getdlopenflags"):
            try:
                global_symbols = os.RTLD_GLOBAL
            except AttributeError:
                from ctypes import RTLD_GLOBAL as global_symbols
            flags = sys.getdlopenflags()
            try:
                sys.setdlopenflags(flags | global_symbols)
                module = _native_module(path)
            finally:
                sys.setdlopenflags(flags)
        else:
            module = _native_module(path)
        if sys.version_info >= (3, 5):
            module.__spec__.loader.exec_module(module)
    except BaseException:
        if dll_directory is not None:
            dll_directory.close()
        raise
    if dll_directory is not None:
        module._dll_directory = dll_directory
    return module


def _install(original):
    # Older importers clear a replaced module's globals as soon as it dies.
    sys.modules[original.__name__] = _load_bridge()


_install(sys.modules[__name__])
