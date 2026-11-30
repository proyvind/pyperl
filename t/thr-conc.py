"""Both workers must make progress while the other worker is executing Perl."""
from tests.thread_helpers import TEST_TIMEOUT, start, tap, temporary_directory
import os

import perl

if not perl.MULTI_PERL:
    print("1..0 # SKIP requires MULTI_PERL")
    raise SystemExit

tap("1..10")


def rendezvous(directory, worker):
    meet = perl.eval(r"""
        use Time::HiRes qw(time sleep);
        sub {
            my ($dir, $worker, $timeout) = @_;
            my $peer = 1 - $worker;
            my @seen;
            for my $step (1..5) {
                open my $marker, '>', "$dir/$worker-$step" or die $!;
                close $marker or die $!;
                my $deadline = time() + $timeout;
                until (-e "$dir/$peer-$step") {
                    die "worker $peer did not reach step $step" if time() >= $deadline;
                    sleep(0.01);
                }
                push @seen, 0 + $step;
            }
            return \@seen;
        }
    """)
    return list(meet(directory, worker, TEST_TIMEOUT))


with temporary_directory() as directory:
    results = [start(rendezvous, directory.replace(os.sep, "/"), worker) for worker in range(2)]
    outcomes = [future.result() for future in results]
for worker, steps in enumerate(outcomes):
    assert steps == [1, 2, 3, 4, 5], steps
    for step in steps:
        print("ok %d" % (worker * 5 + step))
