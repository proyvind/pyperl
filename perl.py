"""Load the same native bridge that Perl loads for Python::Object."""

import ctypes
from importlib.machinery import ExtensionFileLoader
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import sys

from _pyperl_bootstrap import perl_library


def _load_bridge():
    directory = Path(perl_library, "auto", "Python", "Object")
    for suffix in (".so", ".dll", ".bundle"):
        path = directory / ("Object" + suffix)
        if path.is_file():
            break
    else:
        raise ImportError(f"Cannot find the PyPerl extension in {directory}")

    # Additional XS modules loaded by Perl need access to libperl's symbols.
    ctypes.CDLL(str(path), mode=ctypes.RTLD_GLOBAL)
    loader = ExtensionFileLoader(__name__, str(path))
    spec = spec_from_file_location(__name__, path, loader=loader)
    module = module_from_spec(spec)
    loader.exec_module(module)
    return module


sys.modules[__name__] = _load_bridge()
