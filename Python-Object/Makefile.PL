use ExtUtils::MakeMaker;

my $python = $ENV{PYTHON} || 'python';
open my $settings, '-|', $python, 'pyinc.py' or die "Cannot run $python: $!";
my ($pyinc, $pylib, $pysitelib) = <$settings>;
close $settings or die "Could not get Python build settings from $python";
chomp($pyinc, $pylib, $pysitelib);

my @define;
my @libs;

my $multi = ($ENV{PYPERL_MULTI_PERL} || '') eq '1' || -f '../MULTI_PERL';
my $boot = ($ENV{PYPERL_BOOT_FROM_PERL} || '') eq '1' || -f '../BOOT_FROM_PERL';
push(@define, "MULTI_PERL") if $multi;

push(@libs, $pylib) if $boot && length $pylib;

if ($boot) {
    push(@define, "BOOT_FROM_PERL");
    push(@extra, OBJECT => "Object.o $pysitelib/perl.so");
}

if ($^O eq 'MSWin32') {
    my $pylib;
    for (15,16,20) {
	$pylib = "$pyinc\\..\\libs\\python$_.lib";
	last if -f $pylib;
    }
    push(@libs, "\"$pylib\"", "..\\perlpyd.lib");
}

if (@define) {
    push(@extra, DEFINE => join(" ", map "-D$_", @define));
}
if (@libs) {
    if ($^O eq 'MSWin32') {
	push(@extra, LIBS => join(" ", @libs));
    } else {
	push(@extra, LIBS => \@libs);
    }
}

WriteMakefile(
    NAME	 => 'Python::Object',
    VERSION_FROM => 'Object.pm',
    depend       => {'Object$(OBJ_EXT)' => join(' ', glob('../*.h'), 'PerlPyErr.h')},
    INC          => $pyinc,
    @extra,
    dist         => { COMPRESS => 'xz -9f', SUFFIX => 'xz', },
);
