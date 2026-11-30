import tempfile
import unittest
from tests.compat import Case

import perl


class ResourceInterop(Case):
    def test_python_stream_and_perl_handle_have_independent_lifetimes(self):
        with tempfile.TemporaryFile("w+b", 0) as stream:
            stream.write(b"\x00\xffabc")
            stream.seek(0)
            handle = perl.dup_handle(stream, "r+")
            read = perl.eval('sub { sysread($_[0], my $s, 2) // die $!; $s }')
            with perl.byte_strings():
                self.assertEqual(read(handle), b"\0\xff")
            self.assertEqual(stream.tell(), 2)
            other = perl.eval('sub { Python::dup_handle($_[0], "r+") }')(handle)
            perl.eval('sub { close($_[0]) or die $! }')(handle)
            self.assertEqual(other.read(), b"abc")
            other.close()
            self.assertFalse(stream.closed)
        with self.assertRaises(ValueError):
            perl.dup_handle(-1)

    def test_typed_perl_error_preserves_payload_and_stringification(self):
        create = perl.eval("""
            package PyPerlTypedError;
            use overload '""' => sub { $_[0]->{message} };
            sub message { $_[0]->{message} }
            package main; sub { die bless { message => $_[0] }, "PyPerlTypedError" }
        """)
        with self.assertRaisesRegex(perl.PerlError, "ø signal") as caught:
            create("ø signal")
        self.assertEqual(caught.exception.value.__class__, "PyPerlTypedError")
        self.assertEqual(caught.exception.value.message(), "ø signal")
        with self.assertRaisesRegex(perl.PerlError, "ordinary") as plain:
            perl.eval('die "ordinary"')
        self.assertIn("ordinary", plain.exception.value)
        with self.assertRaisesRegex(perl.PerlError, "PyPerlBadString exception") as bad:
            perl.eval("""
                package PyPerlBadString;
                use overload '""' => sub { die "format failed" };
                die bless {}, __PACKAGE__;
            """)
        self.assertEqual(bad.exception.value.__class__, "PyPerlBadString")
        self.assertEqual(perl.eval("21 * 2"), 42)

    def test_imported_constructors_and_comparison(self):
        result = perl.eval('use Python qw(int cmp); Python::cmp(Python::int(4), Python::int(3))')
        self.assertEqual(result, 1)

    def test_modern_perl_objects_and_method_signatures(self):
        if not perl.eval('$] >= 5.038'):
            self.skipTest("Perl class syntax requires 5.38")
        thing = perl.eval("""
            use v5.38; use feature 'class'; no warnings 'experimental::class';
            class PyPerlAmount {
                field $amount :param;
                method times ($n = 2) { $amount * $n }
            }
            PyPerlAmount->new(amount => 21)
        """)
        self.assertEqual(thing.__class__, "PyPerlAmount")
        self.assertEqual(thing.times(), 42)
        self.assertEqual(thing.times(3), 63)
