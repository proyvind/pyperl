"""Both workers must make progress while the other worker is executing Perl."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import tempfile

import perl

if not perl.MULTI_PERL:
    print("1..0 # SKIP requires MULTI_PERL")
    raise SystemExit

print("1..10", flush=True)


def rendezvous(directory, worker):
    meet = perl.eval(r"""
        use Time::HiRes qw(time sleep);
        sub {
            my ($dir, $worker) = @_;
            my $peer = 1 - $worker;
            my @seen;
            for my $step (1..5) {
                open my $marker, '>', "$dir/$worker-$step" or die $!;
                close $marker or die $!;
                my $deadline = time() + 120;
                until (-e "$dir/$peer-$step") {
                    die "worker $peer did not reach step $step" if time() >= $deadline;
                    sleep(0.01);
                }
                push @seen, $step;
            }
            return \@seen;
        }
    """)
    return list(meet(directory, worker))


with tempfile.TemporaryDirectory() as directory, ThreadPoolExecutor(2) as pool:
    results = [pool.submit(rendezvous, Path(directory).as_posix(), worker) for worker in range(2)]
    outcomes = [future.result() for future in results]
for worker, steps in enumerate(outcomes):
    assert steps == [1, 2, 3, 4, 5], steps
    for step in steps:
        print(f"ok {worker * 5 + step}")
