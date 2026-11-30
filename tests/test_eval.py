#!/usr/bin/env python

import unittest
from tests.compat import Case
import perl

class TestPyPerlEval(Case):

    def test_eval(self):
        self.assertEqual(perl.eval("""
Python::exec("n = 4");
Python::eval("n/2");
"""), 2.0);


if __name__ == "__main__":
    unittest.main()
