import pickle
import threading
import unittest
import weakref
from concurrent.futures import ThreadPoolExecutor

import perl
import perlpickle  # Registers the reducer for Perl references.


class TestBridge(unittest.TestCase):
    def test_unicode_and_integer_ranges(self):
        echo = perl.eval("sub { $_[0] }")
        for value in ("Øyvind 🌍\0", "\ud800", 2**63, -2**100, 2**100, b"\xff\0"):
            with self.subTest(value=value):
                self.assertEqual(echo(value), value)
        self.assertEqual(perl.eval("sub { length($_[0]) }")("ø🙂"), 2)
        mapping = perl.get_ref("%")
        mapping["ø🙂\0"] = 42
        self.assertEqual(mapping.get("ø🙂\0"), 42)
        self.assertEqual(mapping.keys(), ["ø🙂\0"])
        self.assertIn("ø🙂\0", mapping)
        del mapping["ø🙂\0"]
        self.assertFalse(mapping)

    def test_python_objects_follow_perl_ownership(self):
        class PythonObject:
            pass

        obj = PythonObject()
        ref = weakref.ref(obj)
        array = perl.array([obj])
        self.assertIs(array[0], obj)
        del obj
        self.assertIsNotNone(ref())
        del array[0]
        self.assertIsNone(ref())

    def test_tied_array_errors_are_python_exceptions(self):
        array = perl.eval("""
            package PyPerlTestArray;
            sub TIEARRAY { bless [], shift }
            sub FETCHSIZE { 2 }
            sub FETCH { die "fetch failed" if $_[1] == 1; return 11 }
            sub STORE { die "store failed" }
            package main;
            tie my @array, 'PyPerlTestArray';
            \\@array;
        """)
        self.assertEqual(len(array), 2)
        self.assertEqual(array[0], 11)
        with self.assertRaisesRegex(perl.PerlError, "fetch failed"):
            _ = array[1]
        with self.assertRaisesRegex(perl.PerlError, "store failed"):
            array[0] = 19
        self.assertEqual(perl.eval("6 * 7"), 42)

    def test_tied_hash_and_callback_errors(self):
        mapping = perl.eval("""
            package PyPerlTestHash;
            sub TIEHASH { bless {}, shift }
            sub FETCH { die "hash fetch failed" }
            sub EXISTS { die "hash exists failed" }
            sub STORE { die "hash store failed" }
            package main;
            tie my %hash, 'PyPerlTestHash';
            \\%hash;
        """)
        with self.assertRaisesRegex(perl.PerlError, "hash fetch failed"):
            mapping.get("key")
        with self.assertRaisesRegex(perl.PerlError, "hash exists failed"):
            "key" in mapping
        with self.assertRaisesRegex(perl.PerlError, "hash store failed"):
            mapping["key"] = 42

        class CallbackError(Exception):
            pass

        def fail():
            raise CallbackError("original traceback")

        original = perl.eval("sub { Python::funcall($_[0]) }")
        with self.assertRaisesRegex(CallbackError, "original traceback"):
            original(fail)

    def test_extended_slices_and_sort(self):
        array = perl.array([5, 1, 3, 2, 4])
        self.assertEqual(list(array[::-2]), [4, 3, 5])
        array[::2] = [7, 8, 9]
        self.assertEqual(list(array), [7, 1, 8, 2, 9])
        with self.assertRaises(ValueError):
            array[::2] = [6]
        self.assertEqual(list(array), [7, 1, 8, 2, 9])
        del array[::-2]
        self.assertEqual(list(array), [1, 2])
        array.extend([4, 3])
        array.sort(key=lambda number: number % 2, reverse=True)
        self.assertEqual(list(array), [1, 3, 2, 4])

    def test_pickle_round_trip_with_python_objects(self):
        source = perl.get_ref("%")
        source["text"] = "Ø 🌍"
        source["binary"] = b"\xff\0"
        source["nested"] = {"number": 2**100}
        restored = pickle.loads(pickle.dumps(source))
        self.assertEqual(dict(restored.items()), dict(source.items()))

    def test_concurrent_and_nested_callbacks(self):
        start = threading.Barrier(4, timeout=10)

        def compute(index):
            callback = perl.eval("sub { $_[0]->($_[1]) + 1 }")
            add_two = perl.eval("sub { $_[0] + 2 }")
            start.wait()
            return [callback(lambda value: add_two(value), index) for _ in range(50)]

        with ThreadPoolExecutor(max_workers=4) as executor:
            results = list(executor.map(compute, range(4)))
        self.assertEqual(results, [[i + 3] * 50 for i in range(4)])


if __name__ == "__main__":
    unittest.main()
