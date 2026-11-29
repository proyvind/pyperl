"""Print Python build settings for MakeMaker."""

from pathlib import Path
import shlex
import sys
import sysconfig

include_dirs = dict.fromkeys(
    [sysconfig.get_path("include"), sysconfig.get_path("platinclude")]
)
print(" ".join("-I" + shlex.quote(path) for path in include_dirs))
library = sysconfig.get_config_var("LDLIBRARY")
for directory in (sysconfig.get_config_var("LIBDIR"), str(Path(sys.base_prefix) / "lib")):
    if directory and library and (Path(directory) / library).is_file():
        name = library.removeprefix("lib").split(".so", 1)[0].removesuffix(".dylib")
        print(f"-L{shlex.quote(directory)} -l{name}")
        break
else:
    print()
print(sysconfig.get_path("platlib"))
