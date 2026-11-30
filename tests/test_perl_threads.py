"""Perl-created ithreads clone Python objects at creation and join."""

import gc
import weakref

import perl
import unittest


has_threads = perl.eval("use Config; $Config{useithreads} && eval { require threads; 1 }")
saved = []


class Remember:
    def __call__(self, value):
        saved.append(value)
        return value[0]


class CannotCopy:
    def __deepcopy__(self, memo):
        raise TypeError("this object belongs to its original thread")


@unittest.skipIf(not has_threads, "Perl is built without ithreads")
class PerlThreadTests(unittest.TestCase):
    def test_children_keep_aliases_and_cycles(self):
        shared = []
        parent = {"items": shared, "alias": shared}
        parent["cycle"] = parent
        children = perl.eval("""sub {
            my ($a, $b) = @_;
            my @workers = map { threads->create(sub {
                my ($left, $right, $value) = @_;
                die "lost identity" unless Python::id($left) == Python::id($right);
                die "lost cycle" unless Python::id($left->{cycle}) == Python::id($left);
                $left->{items}->append($value);
                return $right;
            }, $a, $b, $_) } (17, 23);
            return map { $_->join } @workers;
        }""")(parent, parent, __wantarray__=True)
        self.assertEqual(shared, [])
        self.assertEqual([child["items"] for child in children], [[17], [23]])
        for child in children:
            self.assertIs(child["items"], child["alias"])
            self.assertIs(child["cycle"], child)

    def test_nested_clone_and_rejected_copy(self):
        length = perl.eval("""sub {
            my $value = shift;
            return threads->create(sub {
                my $copy = shift;
                return threads->create(sub { Python::len(shift) }, $copy)->join;
            }, $value)->join;
        }""")
        self.assertEqual(length([19, 23]), 2)
        rejected = perl.eval("""sub {
            my $value = shift;
            return threads->create(sub {
                my $copy = shift;
                eval { Python::id($copy) };
                return "$@";
            }, $value)->join;
        }""")
        for value in (CannotCopy(), lambda: 23, {"callback": lambda: 23}):
            self.assertIn("cannot be copied", rejected(value))

    def test_repeated_reference_to_partially_copied_container(self):
        errors = perl.eval("""sub {
            return threads->create(sub {
                return join "|", map {
                    local $@;
                    eval { Python::id($_) };
                    $@ ? "rejected" : "accepted";
                } @_;
            }, @_)->join;
        }""")
        value = [[], CannotCopy()]
        self.assertEqual(errors(value, value), "rejected|rejected")

    def test_children_release_copies_and_invalidate_child_perl_references(self):
        del saved[:]
        copies = []

        class CopyTracked(Remember):
            def __deepcopy__(self, memo):
                copy = type(self)()
                copies.append(weakref.ref(copy))
                return copy

        invoke = perl.eval("""sub {
            my $call = shift;
            return threads->create(sub { my $cb = shift; $cb->([41]) + 1 }, $call)->join;
        }""")
        self.assertEqual(invoke(CopyTracked()), 42)
        self.assertEqual(len(saved), 1)
        with self.assertRaises(ValueError):
            saved[0][0]
        del saved[:]
        gc.collect()
        self.assertTrue(copies)
        self.assertTrue(all(reference() is None for reference in copies))
