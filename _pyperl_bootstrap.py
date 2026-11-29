"""Locate the bundled Python::Object modules for the embedded Perl."""

from pathlib import Path

perl_library = str(Path(__file__).resolve().with_name("_pyperl"))
