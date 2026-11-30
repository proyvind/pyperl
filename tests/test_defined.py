#!/usr/bin/env python

import unittest
from tests.compat import Case
import perl

class TestPyPerlDefined(Case):

    def setUp(self):
        perl.eval(
                """sub foo;"""
                """sub bar { }"""
                """@baz = ();"""
                """$Foo::bar = 33;""")

    def test_defined(self):
        self.assertFalse(perl.defined("baz"))

        self.assertTrue(perl.defined("foo"))
        self.assertTrue(perl.defined("bar"))

        self.assertTrue(perl.defined("@baz"))

        self.assertTrue(perl.defined("$Foo::bar"))


if __name__ == "__main__":
    unittest.main()
