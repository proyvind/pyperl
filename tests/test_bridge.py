import pickle
import threading
import unittest
import weakref
from tests.thread_helpers import TEST_TIMEOUT, start

import perl
import perlpickle  # Registers the reducer for Perl references.


class TestBridge(unittest.TestCase):
    def test_unicode_class_and_method_names(self):
        obj = perl.eval("""
            use utf8;
            package Måne;
            sub øk { $_[1] + 1 }
            package 星;
            sub liste { (3, 4) }
            package main;
            bless {}, 'Måne'
        """)
        self.assertEqual(obj.__class__, "Måne")
        self.assertIn("Måne=HASH", repr(obj))
        self.assertEqual(obj.øk(41), 42)
        self.assertEqual(perl.callm("øk", obj, 8), 9)
        self.assertIn("method øk of", repr(obj.øk))
        obj.__class__ = "星"
        self.assertEqual(obj.__class__, "星")
        self.assertEqual(obj.liste_tuple(), (3, 4))
        with self.assertRaises(ValueError):
            obj.__class__ = "bad\x00suffix"
        with self.assertRaises(AttributeError):
            getattr(obj, "__class__\x00extra")

    def test_reference_attributes_preserve_errors_and_bound_name(self):
        scalar = perl.get_ref("$")
        self.assertEqual(scalar.__repr__(), repr(scalar))
        with self.assertRaises(AttributeError):
            getattr(scalar, "absent")

        class BrokenTruth:
            def __bool__(self):
                raise LookupError("truth failed")

        with self.assertRaisesRegex(LookupError, "truth failed"):
            scalar.__readonly__ = BrokenTruth()
        self.assertFalse(scalar.__readonly__)

        obj = perl.eval("package PyPerlMethods; sub one { 1 } sub two { 2 }; bless {}, __PACKAGE__")
        method = obj.one

        class ChangeMethod:
            def __bool__(self):
                method.__methodname__ = "two"
                return False

        self.assertEqual(method(__wantarray__=ChangeMethod()), 1)
        self.assertEqual(method(), 2)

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

    def test_perl_aliases_and_reference_ownership(self):
        values = perl.array([21])
        perl.eval("sub { push @{$_[0]}, 42; $_[0] = [7] }")(values)
        self.assertEqual(list(values), [21, 42])

        saved = []
        perl.eval("sub { my $v = [13]; $_[0]->($v); $v = [9] }")(saved.append)
        self.assertEqual(list(saved[0]), [13])

        receiver = perl.eval("sub PyPerlRebind::replace { $_[0] = [] };"
                             "bless { value => 42 }, 'PyPerlRebind'")
        receiver.replace()
        self.assertEqual(receiver["value"], 42)

    def test_concurrent_bound_method_settings(self):
        if perl.MULTI_PERL:
            self.skipTest("a bound Perl method belongs to its worker in this build")
        obj = perl.eval("sub PyPerlRace::left { 1 }; sub PyPerlRace::right { 2 };"
                        "bless {}, 'PyPerlRace'")
        method = obj.left
        ready = threading.Event()

        def exercise(label):
            ready.wait(TEST_TIMEOUT)
            for count in range(100):
                method.__methodname__ = label
                method.__wantarray__ = bool(count % 2)
                self.assertIn(method(), (1, 2, (1,), (2,)))
                self.assertIn(method.__methodname__, ("left", "right"))
                self.assertIn("method", repr(method))

        tasks = [start(exercise, label) for label in ("left", "right", "left", "right")]
        ready.set()
        for task in tasks:
            task.result()

    def test_array_mutation_boundaries(self):
        array = perl.array([])
        self.assertIsNone(array.reverse())
        self.assertIsNone(array.sort(key=int, reverse=True))
        self.assertEqual(list(array), [])
        array.insert(100, 2)
        array.insert(-100, 1)
        array.insert(100, 4)
        array.insert(-1, 3)
        self.assertEqual(list(array), [1, 2, 3, 4])
        for index in (-100, 100):
            with self.assertRaises(IndexError):
                array.pop(index)
        self.assertEqual(list(array), [1, 2, 3, 4])

    def test_array_search_preserves_fetch_errors(self):
        def fail():
            raise IndexError("from tied FETCH")

        array = perl.eval(r"""
            package PyPerlSearch;
            sub TIEARRAY { bless [$_[1]], $_[0] }
            sub FETCHSIZE { 2 }
            sub FETCH { $_[1] == 0 ? 42 : Python::funcall($_[0][0]) }
            package main;
            sub { tie my @a, 'PyPerlSearch', $_[0]; return \@a }
        """)(fail)
        self.assertIn(42, array)
        for search in (lambda: 99 in array, lambda: array.index(99),
                       lambda: array.count(42), lambda: array.remove(99)):
            with self.assertRaisesRegex(IndexError, "from tied FETCH"):
                search()
        self.assertEqual(array[0], 42)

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
        ready = threading.Event()

        def compute(index):
            ready.wait(TEST_TIMEOUT)
            assert ready.is_set()
            callback = perl.eval("sub { $_[0]->($_[1]) + 1 }")
            add_two = perl.eval("sub { $_[0] + 2 }")
            return [callback(lambda value: add_two(value), index) for _ in range(50)]

        workers = [start(compute, i) for i in range(4)]
        ready.set()
        results = [worker.result() for worker in workers]
        self.assertEqual(results, [[i + 3] * 50 for i in range(4)])

    def test_python_object_retained_by_a_perl_worker(self):
        released = threading.Event()

        class Payload:
            def __del__(self):
                released.set()

        def retain():
            value = Payload()
            ref = weakref.ref(value)
            perl.eval("sub { $main::worker_payload = $_[0]; return }")(value)
            return ref

        ref = start(retain).result()
        if not perl.MULTI_PERL:
            self.assertIsNotNone(ref())
            perl.eval("undef $main::worker_payload")
        # Older threading.Thread.join can return before C thread-state cleanup.
        released.wait(TEST_TIMEOUT)
        self.assertTrue(released.is_set())
        self.assertIsNone(ref())


if __name__ == "__main__":
    unittest.main()
