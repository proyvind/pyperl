#!/usr/bin/env python3
"""Run the Perl DBI integration tests against an in-memory SQLite database."""

import unittest

if __name__ == "__main__":
    unittest.main(module="tests.test_dbi_adapters")
