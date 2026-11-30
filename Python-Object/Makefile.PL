use strict;
use warnings;
use ExtUtils::MakeMaker;
use File::Path qw(make_path);
use File::Basename qw(dirname);
use File::Spec;

# Keep the traditional Perl installation entry point. Install forwarders so
# both hosts always load the native module from the selected Python install.
my $python = $ENV{PYTHON} || 'python3';
open my $settings, '-|', $python, '-c',
    'import sysconfig; print(sysconfig.get_path("platlib"))'
    or die "Cannot run $python: $!";
my $site = <$settings>;
close $settings or die "Could not locate Python's installation directory";
chomp $site;
my $bundle = File::Spec->catdir($site, '_pyperl');
$bundle =~ s/([\\'])/\\$1/g;

my %modules;
for my $module ('Python.pm', 'Python/Object.pm', 'Python/Err.pm') {
    my $stub = "forwarders/$module";
    make_path(dirname($stub));
    open my $out, '>', $stub or die "Cannot write $stub: $!";
    print {$out} "use lib '$bundle';\n",
        "my \$file = '$bundle/$module';\n",
        "my \$loaded = do \$file;\n",
        "die \$@ if \$@;\n",
        "die qq{Cannot load \$file: \$!} unless defined \$loaded;\n",
        "\$loaded;\n";
    close $out or die "Cannot close $stub: $!";
    $modules{$stub} = '$(INST_LIB)/' . $module;
}
WriteMakefile(
    NAME => 'Python::Object',
    VERSION_FROM => 'Object.pm',
    XS => {}, C => [], OBJECT => '',
    INST_LIB => 'forwarders/blib/lib',
    INST_ARCHLIB => 'forwarders/blib/arch',
    PM => \%modules,
    clean => { FILES => 'forwarders' },
);
