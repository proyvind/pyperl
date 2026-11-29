#!/usr/bin/env python

import unittest
import perl

class TestPyPerlEval(unittest.TestCase):

    def test_eval(self):
        self.assertEqual(perl.eval("""
Python::exec("print('ok 1'); n = 4");
Python::eval("n/2");
"""), 2.0);


if __name__ == "__main__":
    unittest.main()
