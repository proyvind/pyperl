"""Run the unittest suite, including on Python releases without discovery."""
import glob
import os
import sys
import unittest

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, root)

from tests.compat import SkipTest


def load_tests():
    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    for filename in sorted(glob.glob(os.path.join(root, "tests", "test_*.py"))):
        name = "tests." + os.path.basename(filename)[:-3]
        suite.addTests(loader.loadTestsFromModule(__import__(name, fromlist=["__name__"])))
    return suite


class LegacyRunner(unittest.TextTestRunner):
    def _makeResult(self):
        result = unittest.TextTestRunner._makeResult(self)
        original = result.addError
        result.skipped = []
        def add_error(test, info):
            if issubclass(info[0], SkipTest):
                result.skipped.append((test, str(info[1])))
                self.stream.writeln("skipped: " + str(info[1]))
            else:
                original(test, info)
        result.addError = add_error
        return result


if __name__ == "__main__":
    runner = unittest.TextTestRunner if hasattr(unittest, "SkipTest") else LegacyRunner
    report = runner(verbosity=2).run(load_tests())
    if report.skipped:
        print("Skipped %d checks for unavailable runtime features" % len(report.skipped))
    sys.exit(0 if report.wasSuccessful() else 1)
