#!/usr/bin/env python3
"""Run the Perl DBI integration tests against an in-memory SQLite database."""

import os
import sys
import unittest

if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    unittest.main(module="tests.test_dbi_adapters")
