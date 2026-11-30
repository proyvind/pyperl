"""Interactive shell for the Perl interpreter embedded in Python."""


def main():
    import perl

    shell = perl.eval(r"""
        use Python @Python::EXPORT_OK;
        sub {
            my $term;
            if (-t STDIN) {
                require Term::ReadLine;
                $term = Term::ReadLine->new("perlsh");
            }
            while (defined(my $line = $term ? $term->readline("perlsh> ") : <STDIN>)) {
                chomp $line;
                my $value = eval $line;
                print $@ if $@;
                print "$value\n" if defined $value;
            }
            print "\n" if $term;
        }
    """)
    shell()


if __name__ == "__main__":
    main()
