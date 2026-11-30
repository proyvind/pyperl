import hashlib
from concurrent.futures import ThreadPoolExecutor
from importlib import import_module
from pathlib import Path
import tempfile
import unittest

import perl


class PerlPackageImports(unittest.TestCase):
    def test_imported_function_uses_callers_interpreter(self):
        from perlmod.Digest.MD5 import md5_hex

        data = b"\x00\xff"
        expected = hashlib.md5(data).hexdigest()
        self.assertEqual(md5_hex(data), expected)
        with ThreadPoolExecutor(1) as pool:
            self.assertEqual(pool.submit(md5_hex, data).result(30), expected)

    def test_namespace_exports_and_missing_dependency(self):
        with tempfile.TemporaryDirectory() as directory:
            namespace = Path(directory, "PyPerlImportFixture")
            namespace.mkdir()
            (namespace / "Example.pm").write_text(
                "package PyPerlImportFixture::Example; our @EXPORT = qw(&answer);"
                "sub answer { 42 } sub version { 2 } 1;"
            )
            (namespace / "Broken.pm").write_text(
                "package PyPerlImportFixture::Broken; use PyPerlMissingDependency; 1;"
            )
            perl.eval("sub { unshift @INC, $_[0] }")(directory)
            try:
                with perl.byte_strings():
                    module = import_module("perlmod.PyPerlImportFixture.Example")
                self.assertEqual(module.__all__, ["answer"])
                self.assertEqual(module.answer(), 42)
                self.assertEqual(module.version(), 2)
                with self.assertRaises(AttributeError):
                    module.absent
                with self.assertRaises(ModuleNotFoundError) as missing:
                    import_module("perlmod.PyPerlImportFixture.Missing")
                self.assertEqual(missing.exception.name, "perlmod.PyPerlImportFixture.Missing")
                with self.assertRaisesRegex(ImportError, "PyPerlMissingDependency") as broken:
                    import_module("perlmod.PyPerlImportFixture.Broken")
                self.assertIsInstance(broken.exception.__cause__, perl.PerlError)
            finally:
                perl.eval("sub { @INC = grep { ref || $_ ne $_[0] } @INC }")(directory)
