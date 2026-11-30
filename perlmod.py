# Copyright 2001 ActiveState

"""perlmod - Simplified access to Perl modules

This module provide adaptors that makes it easier to access and use
Perl modules from Python.  It provide classes to encapsulate Perl
modules and Perl classes.

Example usage of an Perl OO module:

   from perlmod import Perl
   HTTP = Perl.HTTP

   ua = Perl.LWP.UserAgent()
   res = ua.request(HTTP.Request("GET", "http://www.python.org"))
   if res.is_success():
       print res.content()
   else:
       print res.status_line()

Another way to do it:

   from perlmod import PerlClass

   # Import classes
   LWP_UserAgent = PerlClass("LWP::UserAgent")
   HTTP_Request  = PerlClass("HTTP::Request")

   # do the stuff
   ua = LWP_UserAgent()
   res = ua.request(HTTP_Request("GET", "http://www.python.org"))
   if res.is_success():
       print res.content()
   else:
       print res.status_line()

An attribute prefixed with '__' is regarded as a class methods:

   from perlmod import Perl
   u = Perl.URI.file.__cwd()  # $u = URI::file->cwd;
   print u

Example usage of an functional style module:

   from perlmod import PerlModule
   print PerlModule("MIME::Base64").encode("foo")

Explicit manual import:

   from perlmod import PerlModule
   encode_base64 = PerlModule("MIME::Base64").encode

   print encode_base64("foo")

Import all functions that are exported by default (@EXPORT):

   from perlmod import PerlModule
   PerlModule("MIME::Base64").__import__("*", locals())   

   print encode_base64("foo")

Python import syntax preserves Perl package capitalization:

   from perlmod.Digest.MD5 import md5_hex
   print(md5_hex(b"abc"))
"""

import re
import sys
import types

try:
    from importlib.util import spec_from_loader
except ImportError:
    spec_from_loader = None

try:
    from builtins import ModuleNotFoundError
except ImportError:
    ModuleNotFoundError = ImportError



class PerlClass:
    def __init__(self, name = None, module=None, ctor="new"):
        self.name = name
        self.module = module or name
        self.ctor = ctor
        
    def __getattr__(self, name):
        if name[:2] == '__':
            if name[-2:] != '__' and name != '__':
                return PerlClass(self.name, module=self.module, ctor=name[2:])
            raise AttributeError(name)
        if self.name:
            name = self.name + "::" + name
        return PerlClass(name)

    def __call__(self, *args):
        import perl
        name = self.name
        perl_require(self.module)
        return perl.callm(*(self.ctor, name) + args)

class PerlModule:
    def __init__(self, name, __wantarray__ = 0):
        self.name = name
        self.wantarray = __wantarray__

    def __getattr__(self, name):
        if name[:2] == '__':
                raise AttributeError(name)
        perl_require(self.name)
        wantarray = self.wantarray
        if len(name) > 6 and name[-6:] == '_tuple':
            name = name[:-6]
            wantarray = 1
        full_name = self.name + "::" + name
        import perl
        func = perl.get_ref(full_name)
        func.__wantarray__ = wantarray
        return func

    def __import__(self, funcs, namespace):
        perl_require(self.name)
        import perl
        if funcs == '*':
            funcs = tuple(perl.get_ref("@" + self.name + "::EXPORT"))
        elif type(funcs) == type(""):
            funcs = (funcs,)
        for f in funcs:
            namespace[f] = perl.get_ref(self.name + "::" + f)

Perl = PerlClass()


def perl_require(module):
    import perl

    # Perl's %INC follows the lifetime of the active interpreter.
    return perl.require(module)


class _PerlPackageFinder:
    """Expose Perl packages only below the perlmod namespace."""

    def find_module(self, fullname, path=None):
        if re.match(r"^perlmod(?:\.[A-Za-z_][A-Za-z_0-9]*)+\Z", fullname):
            return self
        return None

    def find_spec(self, fullname, path=None, target=None):
        if self.find_module(fullname, path) is not None:
            return spec_from_loader(fullname, self, is_package=True)
        return None

    def create_module(self, spec):
        return None

    def load_module(self, fullname):
        if fullname in sys.modules:
            return sys.modules[fullname]
        module = types.ModuleType(fullname)
        module.__loader__ = self
        module.__package__ = fullname
        module.__path__ = []
        sys.modules[fullname] = module
        try:
            self.exec_module(module)
        except BaseException:
            del sys.modules[fullname]
            raise
        return module

    def exec_module(self, module):
        import perl

        name = module.__name__.split(".", 1)[1].replace(".", "::")
        try:
            loaded = perl.call("Python::_pyperl_import_package", name)
        except perl.PerlError as error:
            failure = ImportError("Cannot load Perl package %s: %s" % (name, error))
            failure.name = module.__name__
            raise failure from error
        if loaded is None:
            failure = ModuleNotFoundError("No Perl package named %r" % name)
            failure.name = module.__name__
            raise failure

        def lookup(attribute):
            if not loaded or attribute.startswith("__") or not attribute.isidentifier():
                raise AttributeError(attribute)
            perl_require(name)
            subroutine = name + "::" + attribute
            if not perl.defined(subroutine):
                raise AttributeError("%s has no subroutine %r" % (name, attribute))

            def invoke(*args, **kwargs):
                # Imported functions can be called from another MULTI_PERL thread.
                perl_require(name)
                return perl.call(subroutine, *args, **kwargs)

            invoke.__name__ = invoke.__qualname__ = attribute
            invoke.__module__ = module.__name__
            return invoke

        module.__getattr__ = lookup
        exports = "@" + name + "::EXPORT"
        module.__all__ = []
        if loaded and perl.defined(exports):
            for item in perl.get_ref(exports):
                if isinstance(item, bytes):
                    item = item.decode("ascii", "replace")
                if isinstance(item, str):
                    symbol = item[1:] if item.startswith("&") else item
                    if symbol.isidentifier():
                        module.__all__.append(symbol)
        if sys.version_info < (3, 7):
            # Older module objects do not consult module-level __getattr__.
            # Materialize the package's defined subroutines at import time.
            if loaded:
                for symbol in perl.get_ref("%" + name + "::").keys():
                    if isinstance(symbol, bytes):
                        symbol = symbol.decode("ascii", "replace")
                    if symbol.isidentifier() and not symbol.startswith("__") and perl.defined(name + "::" + symbol):
                        setattr(module, symbol, lookup(symbol))



# importlib searches this module for subpackages after it has been imported.
if __name__ != "__main__":
    if "__path__" not in globals():
        __path__ = []
        sys.meta_path.append(_PerlPackageFinder())
    if globals().get("__spec__") is not None:
        __spec__.submodule_search_locations = __path__
