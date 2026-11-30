"""Test assertions needed on the first Python 3 unittest releases."""

from contextlib import contextmanager
import re
import unittest


class Case(unittest.TestCase):
    if not hasattr(unittest.TestCase, "addCleanup"):
        def addCleanup(self, function, *args, **kwargs):
            self.__dict__.setdefault("_cleanups", []).append((function, args, kwargs))

        def tearDown(self):
            for function, args, kwargs in reversed(getattr(self, "_cleanups", ())):
                function(*args, **kwargs)

    if not hasattr(unittest.TestCase, "assertIs"):
        def assertIs(self, left, right, msg=None):
            self.assertTrue(left is right, msg)

        def assertIsNone(self, value, msg=None):
            self.assertIs(value, None, msg)

        def assertIsNotNone(self, value, msg=None):
            self.assertTrue(value is not None, msg)

        def assertIn(self, item, collection, msg=None):
            self.assertTrue(item in collection, msg)

        def assertNotIn(self, item, collection, msg=None):
            self.assertFalse(item in collection, msg)

    if not hasattr(unittest.TestCase, "assertIsInstance"):
        def assertIsInstance(self, value, cls, msg=None):
            self.assertTrue(isinstance(value, cls), msg)

    if not hasattr(unittest.TestCase, "assertCountEqual"):
        def assertCountEqual(self, left, right):
            self.assertEqual(sorted(left), sorted(right))

    if not hasattr(unittest.TestCase, "subTest"):
        @contextmanager
        def subTest(self, **parameters):
            yield

    if not hasattr(unittest.TestCase, "assertRaisesRegex"):
        @contextmanager
        def _raises(self, expected, pattern=None):
            class Captured:
                pass
            caught = Captured()
            try:
                yield caught
            except expected as error:
                caught.exception = error
                if pattern is not None:
                    self.assertTrue(re.search(pattern, str(error)), str(error))
            else:
                self.fail("%s was not raised" % expected.__name__)

        def assertRaises(self, expected, function=None, *args, **kwargs):
            if function is None:
                return self._raises(expected)
            with self._raises(expected):
                function(*args, **kwargs)

        def assertRaisesRegex(self, expected, pattern):
            return self._raises(expected, pattern)

    if not hasattr(unittest.TestCase, "skipTest"):
        def skipTest(self, reason):
            raise SkipTest(reason)


if hasattr(unittest, "SkipTest"):
    SkipTest = unittest.SkipTest
    skip_if = unittest.skipIf
else:
    class SkipTest(Exception):
        pass

    def skip_if(condition, reason):
        def decorate(function):
            if not condition:
                return function
            def skipped(test):
                test.skipTest(reason)
            return skipped
        return decorate
