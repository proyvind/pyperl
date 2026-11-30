import hashlib
import os
import unittest

import perl
from tests.compat import Case
from tests.thread_helpers import start, temporary_directory


def import_module(name):
    return __import__(name, fromlist=["__name__"])


class PerlPackageImports(Case):
    def test_imported_function_uses_callers_interpreter(self):
        from perlmod.Digest.MD5 import md5_hex

        data = b"\x00\xff"
        expected = hashlib.md5(data).hexdigest()
        self.assertEqual(md5_hex(data), expected)
        self.assertEqual(start(md5_hex, data).result(), expected)

        def import_in_worker():
            from perlmod.Digest.MD5 import md5_hex
            return md5_hex(data)

        self.assertEqual(start(import_in_worker).result(), expected)

    def test_namespace_exports_and_missing_dependency(self):
        with temporary_directory() as directory:
            namespace = os.path.join(directory, "PyPerlImportFixture")
            os.mkdir(namespace)
            with open(os.path.join(namespace, "Example.pm"), "w") as stream:
                stream.write("package PyPerlImportFixture::Example; our @EXPORT = qw(&answer);"
                             "sub answer { 42 } sub version { 2 } "
                             r"sub new { my ($class, %args) = @_; bless \%args, $class } 1;")
            with open(os.path.join(namespace, "Broken.pm"), "w") as stream:
                stream.write("package PyPerlImportFixture::Broken; use PyPerlMissingDependency; 1;")
            perl.eval("sub { unshift @INC, $_[0] }")(directory)
            try:
                with perl.byte_strings():
                    module = import_module("perlmod.PyPerlImportFixture.Example")
                self.assertEqual(module.__all__, ["answer"])
                self.assertEqual(module.answer(), 42)
                self.assertEqual(module.version(), 2)
                perl.eval("sub PyPerlImportFixture::Example::late { 13 }")
                self.assertEqual(module.late(), 13)
                from perlmod import Perl
                instance = Perl.PyPerlImportFixture.Example(label="blå", value=42)
                self.assertEqual(instance["label"], "blå")
                self.assertEqual(instance["value"], 42)
                with self.assertRaises(AttributeError):
                    module.absent
                from perlmod import ModuleNotFoundError
                with self.assertRaises(ModuleNotFoundError) as missing:
                    import_module("perlmod.PyPerlImportFixture.Missing")
                self.assertEqual(missing.exception.name, "perlmod.PyPerlImportFixture.Missing")
                with self.assertRaisesRegex(ImportError, "PyPerlMissingDependency") as broken:
                    import_module("perlmod.PyPerlImportFixture.Broken")
                self.assertIsInstance(broken.exception.__cause__, perl.PerlError)
            finally:
                perl.eval("sub { @INC = grep { ref || $_ ne $_[0] } @INC }")(directory)
